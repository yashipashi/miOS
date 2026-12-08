/* Report the agents that XNU already associates with a single interface. */
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/if.h>
#include <uuid/uuid.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The public SDK omits these two XNU structures. Their layout is in
 * bsd/net/if_private.h and bsd/net/network_agent.h in the port's kernel. */
struct agent_ids {
	char name[IFNAMSIZ];
	uint32_t count;
	uuid_t *ids;
};

struct agent_info {
	uuid_t id;
	char domain[32];
	char type[32];
	char description[128];
	uint32_t flags;
	uint32_t data_size;
	uint8_t *data;
};

#define READ_INTERFACE_AGENTS _IOWR('i', 167, struct agent_ids)
#define READ_AGENT_INFO _IOWR('i', 168, struct agent_info)
enum { MAX_INTERFACE_AGENTS = 64 }; /* IF_MAXAGENTS in bsd/net/if.c */
struct all_agent_ids {
	uint32_t bytes;
	uuid_t *ids;
};
#define READ_ALL_AGENTS _IOWR('i', 190, struct all_agent_ids)

_Static_assert(sizeof(struct agent_ids) == 32, "64-bit interface request");
_Static_assert(sizeof(struct agent_info) == 224, "64-bit agent request");

struct interface_view {
	const char *name;
	uint32_t count;
	uuid_t ids[MAX_INTERFACE_AGENTS];
};

static void
print_agent(const struct agent_info *agent)
{
	printf("domain=%.*s type=%.*s registered=%d active=%d network-provider=%d flags=0x%x",
	    (int)sizeof(agent->domain), agent->domain, (int)sizeof(agent->type), agent->type,
	    !!(agent->flags & 0x1), !!(agent->flags & 0x2), !!(agent->flags & 0x40), agent->flags);
}

static int
report(int fd, struct interface_view *view, int cellular_only)
{
	const char *name = view->name;
	struct ifreq interface = {0};
	struct agent_ids list = {0};

	if (strlcpy(interface.ifr_name, name, sizeof(interface.ifr_name)) >= sizeof(interface.ifr_name)) {
		fprintf(stderr, "Interface name is too long\n");
		return 1;
	}
	if (ioctl(fd, SIOCGIFFLAGS, &interface) < 0) {
		fprintf(stderr, "%s: interface flags: %s\n", name, strerror(errno));
		return 1;
	}
	printf("%s index=%u up=%d running=%d\n", name, if_nametoindex(name),
	    !!(interface.ifr_flags & IFF_UP), !!(interface.ifr_flags & IFF_RUNNING));

	strlcpy(list.name, name, sizeof(list.name));
	list.count = MAX_INTERFACE_AGENTS;
	list.ids = view->ids;
	if (ioctl(fd, READ_INTERFACE_AGENTS, &list) < 0) {
		fprintf(stderr, "%s: agent list: %s\n", name, strerror(errno));
		return 1;
	}
	if (list.count > MAX_INTERFACE_AGENTS) {
		fprintf(stderr, "%s: incompatible agent-list capacity\n", name);
		return 1;
	}
	view->count = list.count;
	printf("attached agents=%u\n", list.count);
	for (uint32_t i = 0; i < list.count; i++) {
		struct agent_info agent = {0};
		memcpy(agent.id, view->ids[i], sizeof(agent.id));
		if (ioctl(fd, READ_AGENT_INFO, &agent) < 0) {
			/* The owner may have withdrawn the agent after the snapshot. */
			if (errno == ENOENT) {
				puts("agent withdrawn during lookup");
				continue;
			}
			fprintf(stderr, "%s: agent details: %s\n", name, strerror(errno));
			return 1;
		}
		if (!cellular_only || !strncmp(agent.domain, "Cellular", sizeof(agent.domain))) {
			print_agent(&agent);
			putchar('\n');
		}
	}
	return 0;
}

static int
report_global(int fd, const struct interface_view *views, size_t count)
{
	struct all_agent_ids all = {0};
	/* XNU requires exactly the current size on the second read. Retry a
	 * changing registry, but honor refusal of the initial size request. */
	for (int attempt = 0; attempt < 3; attempt++) {
		all.bytes = 0;
		if (ioctl(fd, READ_ALL_AGENTS, &all) < 0) {
			fprintf(stderr, "Global registry unavailable to this process: %s\n", strerror(errno));
			return 1;
		}
		if (!all.bytes) {
			puts("Global registry is empty");
			return 0;
		}
		if (all.bytes % sizeof(uuid_t) || all.bytes > 1024 * 1024) {
			fprintf(stderr, "Unexpected global registry size\n");
			return 1;
		}
		all.ids = malloc(all.bytes);
		if (!all.ids) return 1;
		if (ioctl(fd, READ_ALL_AGENTS, &all) == 0) break;
		int error = errno;
		free(all.ids);
		all.ids = NULL;
		if (error != EINVAL || attempt == 2) {
			fprintf(stderr, "Global registry snapshot failed: %s\n", strerror(error));
			return 1;
		}
	}
	printf("Global registry agents=%zu\n", all.bytes / sizeof(uuid_t));
	int status = 0;
	for (size_t i = 0; i < all.bytes / sizeof(uuid_t); i++) {
		struct agent_info agent = {0};
		memcpy(agent.id, all.ids[i], sizeof(agent.id));
		if (ioctl(fd, READ_AGENT_INFO, &agent) < 0) {
			if (errno != ENOENT) {
				fprintf(stderr, "Global agent details unavailable: %s\n", strerror(errno));
				status = 1;
				break;
			}
			continue;
		}
		if (strncmp(agent.domain, "Cellular", sizeof(agent.domain))) continue;
		print_agent(&agent);
		printf(" interfaces=");
		int attached = 0;
		for (size_t k = 0; k < count; k++) {
			for (uint32_t j = 0; j < views[k].count; j++) {
				if (!memcmp(agent.id, views[k].ids[j], sizeof(agent.id))) {
					printf("%s%s", attached ? "," : "", views[k].name);
					attached++;
				}
			}
		}
		puts(attached ? "" : "(none observed)");
	}
	free(all.ids);
	return status;
}

static int
report_all(int fd)
{
	struct if_nameindex *interfaces = if_nameindex();
	if (!interfaces) {
		perror("if_nameindex");
		return 1;
	}
	size_t count = 0;
	while (interfaces[count].if_name) count++;
	struct interface_view *views = calloc(count ? count : 1, sizeof(*views));
	if (!views) {
		if_freenameindex(interfaces);
		return 1;
	}
	int status = 0;
	for (size_t i = 0; i < count; i++) {
		views[i].name = interfaces[i].if_name;
		if (report(fd, &views[i], 1)) status = 1;
	}
	if (report_global(fd, views, count)) status = 1;
	free(views);
	if_freenameindex(interfaces);
	return status;
}

int
main(int argc, char **argv)
{
	if (argc > 2) {
		fprintf(stderr, "usage: interface-agents [interface|--all]\n");
		return 2;
	}
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("socket");
		return 1;
	}
	struct interface_view view = {.name = argc == 2 ? argv[1] : "pdp_ip0"};
	int status = !strcmp(view.name, "--all") ? report_all(fd) : report(fd, &view, 0);
	close(fd);
	return status;
}
