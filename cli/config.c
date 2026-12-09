#include "config.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static char g_dir[1024];
static char g_voices[1100];

const char* config_dir(void) {
    if (!g_dir[0]) {
        const char* override = getenv("CLEARLY_HOME");
        if (override && *override) snprintf(g_dir, sizeof(g_dir), "%s", override);
        else snprintf(g_dir, sizeof(g_dir), "%s/.clearly", getenv("HOME") ? getenv("HOME") : ".");
        mkdir(g_dir, 0700);
    }
    return g_dir;
}

const char* config_voices_dir(void) {
    if (!g_voices[0]) {
        snprintf(g_voices, sizeof(g_voices), "%s/voices", config_dir());
    }
    return g_voices;
}

static void trim(char* s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = 0;
}

void config_load(config_t* c) {
    memset(c, 0, sizeof(*c));
    c->channel = 1;
    char path[1200];
    snprintf(path, sizeof(path), "%s/config", config_dir());
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char* eq = strncmp(line, "level.", 6) ? strchr(line, '=') : strrchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char* k = line;
        const char* v = eq + 1;
        if (!strcmp(k, "input_uid")) snprintf(c->input_uid, sizeof(c->input_uid), "%s", v);
        else if (!strcmp(k, "input_name")) snprintf(c->input_name, sizeof(c->input_name), "%s", v);
        else if (!strcmp(k, "channel")) c->channel = atoi(v);
        else if (!strncmp(k, "level.", 6) && c->n_levels < CONFIG_LEVELS) {
            snprintf(c->levels[c->n_levels].uid, sizeof(c->levels[0].uid), "%s", k + 6);
            c->levels[c->n_levels++].db = strtof(v, NULL);
        }
    }
    fclose(f);
}

int config_save(const config_t* c) {
    char path[1200];
    snprintf(path, sizeof(path), "%s/config", config_dir());
    FILE* f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "input_uid=%s\ninput_name=%s\nchannel=%d\n", c->input_uid, c->input_name, c->channel);
    for (int i = 0; i < c->n_levels; i++) fprintf(f, "level.%s=%.1f\n", c->levels[i].uid, c->levels[i].db);
    return fclose(f);
}

float config_level(const config_t* c, const char* uid) {
    for (int i = 0; i < c->n_levels; i++)
        if (!strcmp(c->levels[i].uid, uid)) return c->levels[i].db;
    return NAN;
}

// Most recent first; the oldest entry drops out when the list is full.
void config_set_level(config_t* c, const char* uid, float db) {
    int at = c->n_levels < CONFIG_LEVELS ? c->n_levels : CONFIG_LEVELS - 1;
    for (int i = 0; i < c->n_levels; i++)
        if (!strcmp(c->levels[i].uid, uid)) at = i;
    if (at == c->n_levels) c->n_levels++;
    memmove(&c->levels[1], &c->levels[0], sizeof(c->levels[0]) * (size_t)at);
    snprintf(c->levels[0].uid, sizeof(c->levels[0].uid), "%s", uid);
    c->levels[0].db = db;
}
