/* The dialogue log (dialogue_log.c): the conversation lines so far, with who said them */
#pragma once
#include <stdint.h>

typedef struct {
    char name[48];          /* as the name plate showed it (UTF-8) */
    char text[512];         /* the box's text, '\n' between its lines (UTF-8) */
    int divider;            /* the first line of a new scene */
} DlogLine;

void dlog_line(uint32_t name, uint32_t text);   /* code patch: a line shown */
void dlog_waiting(void);                        /* code patch: a line waits for Cross (each frame) */
void dlog_file(const char *path);               /* a game file loaded (a scene's script: a divider) */
int dlog_count(void);
const DlogLine *dlog_get(int i);                /* 0 the oldest */
int dlog_conversation(void);                    /* a conversation box is up */
int dlog_pad(uint16_t buttons);                 /* 1: Triangle is the log's this frame */
