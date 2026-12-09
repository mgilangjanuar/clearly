#ifndef CLEARLY_CONFIG_H
#define CLEARLY_CONFIG_H

#define CONFIG_LEVELS 8

typedef struct {
    char input_uid[256];
    char input_name[256];
    int channel;
    struct {
        char uid[256];
        float db;
    } levels[CONFIG_LEVELS];
    int n_levels;
} config_t;

const char* config_dir(void);
// Voice profiles of earlier versions; never created, only offered for deletion.
const char* config_voices_dir(void);
void config_load(config_t* c);
int config_save(const config_t* c);
// Speaking level of the nearest talker last heard on this mic, NAN when unknown.
float config_level(const config_t* c, const char* uid);
void config_set_level(config_t* c, const char* uid, float db);

#endif
