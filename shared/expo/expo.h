/* expo.h -- first launch walkthrough (--stage-expo and [W] in the menu).
 *
 * This module only decides the order of the steps and remembers how far the
 * user got. Every step is done by the client, through expo_ops_t, so it runs
 * the same code as the menu. */
#ifndef HT_EXPO_H
#define HT_EXPO_H

typedef struct {
    const char *sensor_name; /* NULL when no sensor was detected */
    unsigned vid, pid;
    int can_enroll;          /* 0: detected only, the walkthrough ends early */
    int can_deploy;

    void (*pair)(void);      /* NULL when the sensor needs no pairing step */
    void (*calibrate)(void); /* NULL when the sensor has no calibration */
    void (*enroll)(void);
    int  (*verify)(void);    /* 1 = the finger matched, 0 = it did not */
    int  (*deploy)(void);    /* 1 = deployed */
    void (*settings)(void);
} expo_ops_t;

/* 1 until the walkthrough has been offered once on this Mac. */
int expo_never_run(void);

/* Runs the walkthrough. first_launch asks before starting. */
void expo_run(const expo_ops_t *ops, int first_launch);

#endif
