#ifndef CLEARLY_CONFIG_H
#define CLEARLY_CONFIG_H

typedef struct {
    char input_uid[256];
    char input_name[256];
    int channel;
    char allow[512];
} config_t;

const char* config_dir(void);
const char* config_voices_dir(void);
void config_load(config_t* c);
int config_save(const config_t* c);

#endif
