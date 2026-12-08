#ifndef MT6855_VOICE_H
#define MT6855_VOICE_H

#include <stdint.h>
#define MT6855_MAX_CALLS 8
struct mt6855_call {
	uint8_t id, direction, state, mode, multiparty;
	char number[24]; /* remote party, from +CLCC; never logged */
};
struct mt6855_calls {
	uint8_t count;
	struct mt6855_call calls[MT6855_MAX_CALLS];
};

/* The single active 3GPP application on this board. */
struct mt6855_sim {
	uint8_t present, app_state, aid_len, aid[16];
	uint8_t pin1_state, pin1_left, puk1_left, pin2_left, puk2_left;
};

struct mt6855_serving {
	uint8_t registration, cs_attach, ps_attach, network, radio;
	uint8_t serving_state, nr_state; /* +xREG: 1 home, 5 roaming, 0 unknown */
};

#ifdef __cplusplus
extern "C" {
#endif
int mt6855_voice_calls(struct mt6855_calls *calls);
int mt6855_sim_status(struct mt6855_sim *sim);
int mt6855_operating_mode(uint8_t *mode);
int mt6855_serving_system(struct mt6855_serving *status);
unsigned mt6855_voice_generation(void);
int mt6855_voice_control(uint8_t id, int answer);
int mt6855_voice_dial(const char *number, uint8_t *id);
/* Internal result outside the QMI error range, returned only while the
 * original attach transaction can still be polled on its owning channel. */
enum { MT6855_ATTACH_PENDING = 0x10000 };
unsigned mt6855_initial_attach_step(const char *apn, uint32_t *epoch, uint64_t deadline, int resume);
#ifdef __cplusplus
}
#endif
#endif
