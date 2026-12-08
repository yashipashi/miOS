// The iOS 16 PCI transport discovers command channels by this IOService class
// and ABPInterfaceProtocol. The Moto implements the commands over CCCI UART2.
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include "MT6855VoiceQMUX.h"

class AppleBasebandPCIInterface : public IOService {
	OSDeclareDefaultStructors(AppleBasebandPCIInterface);
	bool matches(OSDictionary *table) const {
		OSObject *wanted = table->getObject("ABPInterfaceProtocol");
		return !wanted || wanted->isEqualTo(getProperty("ABPInterfaceProtocol"));
	}
public:
	bool matchPropertyTable(OSDictionary *table, SInt32 *score) override {
		return IOService::matchPropertyTable(table, score) && matches(table);
	}
	bool matchPropertyTable(OSDictionary *table) override {
		return IOService::matchPropertyTable(table) && matches(table);
	}
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService);

class MT6855VoiceChannelClient : public IOUserClient {
	OSDeclareDefaultStructors(MT6855VoiceChannelClient);
	struct Read {
		IOMemoryDescriptor *memory;
		OSAsyncReference64 reference;
	};
	static constexpr unsigned Depth = 64, Reports = Depth - 16;
	Read readers[Depth];
	mt6855::Packet *packets;
	unsigned nread, nframes;
	mt6855::VoiceQMUX qmux;
	unsigned generation, idlePolls, nullWrites, statTicks;
	uint64_t statRequests, statDelivered, statReads, statDropped;
	bool nullPipe;
	char pipeName[12];
	bool active;
	task_t owner;
	IOLock *lock;
	IOWorkLoop *loop;
	IOTimerEventSource *timer;

	static void complete(OSAsyncReference64 ref, IOReturn result, uint64_t length, unsigned count = 1) {
		io_user_reference_t arg = length;
		sendAsyncResult64(ref, result, &arg, count);
		releaseAsyncReference64(ref);
	}
	static bool reference(IOExternalMethodArguments *a, OSAsyncReference64 ref) {
		if (!a->asyncWakePort || !a->asyncReference || !a->asyncReferenceCount ||
		    a->asyncReferenceCount > kOSAsyncRef64Count) return false;
		memcpy(ref, a->asyncReference, sizeof(ref[0]) * a->asyncReferenceCount);
		return true;
	}
	void discardReads() {
		for (unsigned i = 0; i < nread; i++) {
			Read &r = readers[i];
			r.memory->complete();
			r.memory->release();
			complete(r.reference, kIOReturnAborted, 0);
		}
		nread = 0;
	}
	void flush() {
		while (nread && nframes) {
			Read &r = readers[0];
			const auto &p = packets[0];
			bool fits = r.memory->getLength() >= p.size;
			unsigned written = fits ? r.memory->writeBytes(0, p.bytes, p.size) : 0;
			IOReturn status = !fits ? kIOReturnOverrun : written == p.size ? kIOReturnSuccess : kIOReturnVMError;
			r.memory->complete();
			r.memory->release();
			complete(r.reference, status, written);
			if (status == kIOReturnSuccess) statDelivered++; else statDropped++;
			memmove(readers, readers + 1, --nread * sizeof(Read));
			if (status != kIOReturnSuccess)
				IOLog("MT6855 voice: %s frame of %u bytes (svc 0x%02x msg 0x%04x) dropped: read buffer %llu, status 0x%x\n",
				    pipeName, p.size, p.bytes[4], p.bytes[4] ? mt6855::le16(p.bytes + 9) : mt6855::le16(p.bytes + 8),
				    (unsigned long long)r.memory->getLength(), status);
			// Never let one frame block the queue: a reply that cannot be delivered is dropped.
			memmove(packets, packets + 1, --nframes * sizeof(packets[0]));
		}
	}
	static void poll(OSObject *target, IOTimerEventSource *) {
		auto *self = OSDynamicCast(MT6855VoiceChannelClient, target);
		if (!self) return;
		IOLockLock(self->lock);
		if (self->active) {
			self->updateCalls();
			self->qmux.pollInitialAttach(self->packets, Depth, self->nframes);
			self->qmux.pollCardStatus(self->packets, Reports, self->nframes);
			self->qmux.pollModeStatus(self->packets, Reports, self->nframes);
			self->qmux.pollNetwork(self->packets, Reports, self->nframes);
			self->qmux.pollMessages(self->packets, Reports, self->nframes);
			self->qmux.pollActivation(self->packets, Reports, self->nframes);
			if (++self->statTicks % 80 == 0)
				IOLog("MT6855 voice: %s requests %llu delivered %llu dropped %llu reads %llu, now %u queued %u reads\n",
				    self->pipeName, self->statRequests, self->statDelivered, self->statDropped, self->statReads,
				    self->nframes, self->nread);
			self->flush();
			self->timer->setTimeoutMS(250);
		}
		IOLockUnlock(self->lock);
	}
	void updateCalls() {
		unsigned current = mt6855_voice_generation();
		if (idlePolls < 8) idlePolls++;
		// Poll periodically for missed events and immediately for a new subscriber.
		if (nframes >= Reports || !qmux.needsCallStatus(current != generation || idlePolls == 8)) return;
		mt6855_calls calls = {};
		if (mt6855_voice_calls(&calls) || !qmux.enqueueCallStatus(calls, packets, Reports, nframes)) return;
		generation = current;
		idlePolls = 0;
	}
	void closeChannel() {
		if (!active) return;
		active = false;
		timer->cancelTimeout();
		discardReads();
		nframes = 0;
		idlePolls = 0;
		qmux.forgetDataHandles();
		qmux.reset();
	}
	IOReturn transfer(unsigned selector, IOExternalMethodArguments *a) {
		OSAsyncReference64 ref = {};
		bool async = a->asyncWakePort != MACH_PORT_NULL;
		if (async && !reference(a, ref)) return kIOReturnBadArgument;
		if (selector == 6 || selector == 7) {
			if (a->scalarInputCount > 1) return kIOReturnBadArgument;
			if (selector == 6) discardReads();
			if (async) complete(ref, kIOReturnSuccess, 0, 0);
			return kIOReturnSuccess;
		}
		if (selector != 2 && selector != 3) return kIOReturnUnsupported;
		bool writing = selector == 2;
		IOMemoryDescriptor *memory = nullptr;
		unsigned length;
		if (async) {
			if (a->scalarInputCount != 2 || !a->scalarInput || !a->scalarInput[0] ||
			    !a->scalarInput[1] || a->scalarInput[1] > 65536) return kIOReturnBadArgument;
			length = static_cast<unsigned>(a->scalarInput[1]);
			memory = IOMemoryDescriptor::withAddressRange(a->scalarInput[0], length,
			    writing ? kIODirectionOut : kIODirectionIn, owner);
			if (!memory) return kIOReturnNoMemory;
		} else {
			memory = writing ? a->structureInputDescriptor : a->structureOutputDescriptor;
			if (memory) {
				if (!memory->getLength() || memory->getLength() > 65536) return kIOReturnBadArgument;
				memory->retain();
				length = static_cast<unsigned>(memory->getLength());
			} else {
				if (!(writing ? a->structureInput : a->structureOutput)) return kIOReturnBadArgument;
				length = writing ? a->structureInputSize : a->structureOutputSize;
			}
		}
		if (memory && memory->prepare() != kIOReturnSuccess) { memory->release(); return kIOReturnVMError; }
		IOReturn status = kIOReturnSuccess;
		unsigned used = 0;
		if (writing) {
			uint8_t request[1024];
			if (!length || length > sizeof(request)) status = kIOReturnMessageTooLarge;
			else if (nullPipe) {
				// refs/diag: the modem side never asks for anything; accept and drop.
				if (nullWrites++ < 4) IOLog("MT6855 voice: %s write of %u bytes dropped\n", pipeName, length);
				used = length;
			} else {
				// A client that stopped reading must not block requests: drop the oldest frames.
				while (nframes > Depth - 4) memmove(packets, packets + 1, --nframes * sizeof(packets[0]));
				if (memory) {
					if (memory->readBytes(0, request, length) != length) status = kIOReturnVMError;
				} else memcpy(request, a->structureInput, length);
				if (!status) statRequests++;
				if (!status && !qmux.handle(request, length, packets, Depth, nframes)) status = kIOReturnBadArgument;
				if (!status) {
					used = length;
					qmux.discardInactiveStatus(packets, nframes);
					flush();
				}
			}
		} else if (async) {
			if (nread == Depth) status = kIOReturnNoResources;
			else {
				statReads++;
				Read &r = readers[nread++];
				memcpy(r.reference, ref, sizeof(ref));
				r.memory = memory; // pending read owns the prepared descriptor and completion
				flush();
				return kIOReturnSuccess;
			}
		} else if (!nframes) status = kIOReturnNotReady;
		else if (length < packets[0].size) status = kIOReturnOverrun;
		else {
			const auto &p = packets[0];
			used = p.size;
			if (memory) {
				if (memory->writeBytes(0,p.bytes,used) != used) status = kIOReturnVMError;
				else a->structureOutputDescriptorSize = used;
			} else { memcpy(a->structureOutput,p.bytes,used); a->structureOutputSize = used; }
			if (!status) memmove(packets, packets + 1, --nframes * sizeof(packets[0]));
		}
		if (memory) { memory->complete(); memory->release(); }
		if (async && !status) complete(ref, status, used);
		return status;
	}
public:
	bool initWithTask(task_t task, void *security, UInt32 type) override {
		if (type || !telephonyClient(task) || !IOUserClient::initWithTask(task, security, type)) return false;
		owner = task;
		lock = IOLockAlloc();
		packets = static_cast<mt6855::Packet *>(IOMallocZero(sizeof(mt6855::Packet) * Depth));
		return lock != nullptr && packets != nullptr;
	}
	bool start(IOService *provider) override {
		if (!IOUserClient::start(provider)) return false;
		OSString *proto = OSDynamicCast(OSString, provider->getProperty("ABPInterfaceProtocol"));
		strlcpy(pipeName, proto ? proto->getCStringNoCopy() : "?", sizeof(pipeName));
		nullPipe = strncmp(pipeName, "qmux", 4) != 0;
		loop = IOWorkLoop::workLoop();
		timer = IOTimerEventSource::timerEventSource(this, &poll);
		return loop && timer && loop->addEventSource(timer) == kIOReturnSuccess;
	}
	void stop(IOService *provider) override {
		IOLockLock(lock);
		closeChannel();
		IOLockUnlock(lock);
		if (loop && timer) loop->removeEventSource(timer);
		IOUserClient::stop(provider);
	}
	void free() override {
		OSSafeReleaseNULL(timer);
		OSSafeReleaseNULL(loop);
		if (lock) IOLockFree(lock);
		if (packets) IOFree(packets, sizeof(mt6855::Packet) * Depth);
		IOUserClient::free();
	}
	IOReturn clientClose() override {
		IOLockLock(lock);
		closeChannel();
		IOLockUnlock(lock);
		terminate();
		return kIOReturnSuccess;
	}
	IOReturn externalMethod(uint32_t s, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) override {
		if (!a || !lock || !timer) return kIOReturnNotReady;
		IOLockLock(lock);
		IOReturn status;
		if (isInactive() || !getProvider()) status = kIOReturnOffline;
		else if (s == 0) {
			if (!scalarShape(a,1,0)) status = kIOReturnBadArgument;
			else { // several streams per pipe (ABM opens qmux2 twice) and a restarted CommCenter may overlap
				if (!active) IOLog("MT6855 voice: %s channel opened\n", pipeName);
				active = true;
				qmux.enableAttachPolling(mt6855_initial_attach_step);
				timer->setTimeoutMS(1);
				status = kIOReturnSuccess;
			}
		} else if (s == 1 && scalarShape(a,0,0)) { closeChannel(); status = kIOReturnSuccess; }
		else status = active ? transfer(s,a) : kIOReturnNotOpen;
		IOLockUnlock(lock);
		return status;
	}
};
OSDefineMetaClassAndStructors(MT6855VoiceChannelClient, IOUserClient);

/* The integrated modem is started by Motorola's bootloader and CCCI. Expose
 * its real startup result, and explicitly reject Qualcomm-specific boot
 * operations so foreign images never reach the MediaTek firmware path. */
class MT6855BootChannelClient : public IOUserClient {
	OSDeclareDefaultStructors(MT6855BootChannelClient);
public:
	bool initWithTask(task_t task, void *security, UInt32 type) override {
		return !type && telephonyClient(task) && IOUserClient::initWithTask(task, security, type);
	}
	IOReturn clientClose() override {
		IOService *provider = getProvider();
		if (provider && provider->isOpen(this)) provider->close(this);
		terminate();
		return kIOReturnSuccess;
	}
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *, OSObject *, void *) override {
		IOService *provider = getProvider();
		if (!args || !provider || isInactive()) return kIOReturnNotReady;
		if (selector == 0 && scalarShape(args,1,0)) {
			if (!(provider->isOpen(this) || provider->open(this))) return kIOReturnExclusiveAccess;
			return kIOReturnSuccess;
		}
		if (!provider->isOpen(this)) return kIOReturnNotOpen;
		if (selector == 1 && scalarShape(args,0,0)) {
			provider->close(this);
			return kIOReturnSuccess;
		}
		if (selector == 7 && scalarShape(args,1,0))
			return mt6855_md_request_power(true,false) ? kIOReturnNotReady : kIOReturnSuccess;
		if (selector == 5 && args->scalarInputCount == 1 && args->scalarInput)
			IOLog("MT6855 boot: requested PCI boot register %llu; not provided by CCIF\n",
			    args->scalarInput[0]);
		else IOLog("MT6855 boot: unsupported native loader operation %u\n",selector);
		return kIOReturnUnsupported;
	}
};
OSDefineMetaClassAndStructors(MT6855BootChannelClient, IOUserClient);

static bool publishChannel(IOService *provider, const char *name, const char *clientClass, unsigned index)
{
	auto *channel = OSTypeAlloc(AppleBasebandPCIInterface);
	if (!channel) return false;
	bool attached = channel->init() && channel->setProperty("ABPInterfaceProtocol", name) &&
	    channel->setProperty("ABPInterfaceIndex", index, 32) &&
	    channel->setProperty("IOUserClientClass", clientClass) && channel->attach(provider);
	bool started = attached && channel->start(provider);
	if (started) channel->registerService();
	else if (attached) channel->detach(provider);
	channel->release();
	return started;
}

/* libPCITransport selects the command-channel family by discovering its
 * controller. All channels here run over the board's single CCIF device. */
class AppleBasebandPCIControl : public IOService {
	OSDeclareDefaultStructors(AppleBasebandPCIControl);
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService);

class MT6855CommandControlClient : public IOUserClient {
	OSDeclareDefaultStructors(MT6855CommandControlClient);
public:
	bool initWithTask(task_t task, void *security, UInt32 type) override {
		return type == 0 && telephonyClient(task) && IOUserClient::initWithTask(task, security, type);
	}
	IOReturn clientClose() override {
		IOService *provider = getProvider();
		if (provider && provider->isOpen(this)) provider->close(this);
		terminate();
		return kIOReturnSuccess;
	}
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *, OSObject *, void *) override {
		IOService *provider = getProvider();
		if (isInactive() || !provider) return kIOReturnOffline;
		if (selector == 0 && scalarShape(args, 1, 0))
			return kIOReturnSuccess; /* shared by CommCenter, abm-helper and restarts */
		if (selector == 1 && scalarShape(args, 0, 0)) {
			if (provider->isOpen(this)) provider->close(this);
			return kIOReturnSuccess;
		}
		/* The iOS diagnostic trace pipe is not implemented by this modem. */
		return kIOReturnUnsupported;
	}
};
OSDefineMetaClassAndStructors(MT6855CommandControlClient, IOUserClient);

static bool publishVoiceController(IOService *provider)
{
	auto *control = OSTypeAlloc(AppleBasebandPCIControl);
	if (!control) return false;
	bool attached = control->init() &&
	    control->setProperty("IOUserClientClass", "MT6855CommandControlClient") &&
	    control->setProperty("bootstage", 2ull, 32) && /* ABM: below 2 is down */
	    control->attach(provider);
	bool ready = attached && control->start(provider);
	if (ready) {
		const char *const names[] = {"diag", "refs", "qmux1", "qmux2"};
		unsigned index = 2;
		for (const char *name : names) {
			if (publishChannel(control, name, "MT6855VoiceChannelClient", index++)) IOLog("MT6855 voice: registered %s\n", name);
			else IOLog("MT6855 voice: cannot publish %s\n", name);
		}
		if (!publishChannel(control, "pbl", "MT6855BootChannelClient", 0))
			IOLog("MT6855 boot: cannot publish boot channel\n");
		control->registerService();
	} else if (attached) control->detach(provider);
	control->release();
	return ready;
}
