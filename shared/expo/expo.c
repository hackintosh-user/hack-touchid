/* expo.c -- see expo.h. */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "expo.h"

/* Root owned, so a user cannot plant a link for the root client to follow. */
#define EXPO_DIR   "/Library/Application Support/HackTouchID"
#define EXPO_STATE EXPO_DIR "/expo.state"

typedef enum { S_PAIR, S_CALIBRATE, S_ENROLL, S_VERIFY, S_DEPLOY, S_SETTINGS, S_DONE } step_t;

static const char *const STEP_NAME[] = {
    "Pair", "Calibrate", "Enroll", "Verify", "Deploy", "Settings", "Done"
};

int expo_never_run(void) {
    return access(EXPO_STATE, F_OK) != 0;
}

static void save_state(unsigned vid, unsigned pid, int next) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%04x:%04x %d\n", vid, pid, next);
    (void)mkdir(EXPO_DIR, 0755);
    int fd = open(EXPO_STATE, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) return; /* not fatal: the walkthrough just cannot resume */
    ssize_t w = write(fd, buf, (size_t)n);
    (void)w;
    close(fd);
}

/* The saved next step for this sensor, or S_PAIR. */
static int load_state(unsigned vid, unsigned pid) {
    FILE *f = fopen(EXPO_STATE, "r");
    if (!f) return S_PAIR;
    unsigned v = 0, p = 0;
    int next = S_PAIR;
    int got = fscanf(f, "%4x:%4x %d", &v, &p, &next);
    fclose(f);
    return (got == 3 && v == vid && p == pid && next > S_PAIR && next < S_DONE) ? next : S_PAIR;
}

/* First letter of the answer, upper case. def for Return, 'Q' at end of input. */
static char ask(const char *question, char def) {
    char line[32];
    printf("%s ", question);
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin)) {
        printf("\n");
        return 'Q';
    }
    if (line[0] == '\n') return def;
    return (char)toupper((unsigned char)line[0]);
}

static void heading(int number, int total, const char *title, const char *text) {
    printf("\n--- Step %d of %d: %s ---\n%s\n", number, total, title, text);
}

static int applies(const expo_ops_t *o, int step) {
    if (step == S_PAIR) return o->pair != NULL;
    if (step == S_CALIBRATE) return o->calibrate != NULL;
    if (step == S_DEPLOY) return o->can_deploy;
    return 1;
}

void expo_run(const expo_ops_t *o, int first_launch) {
    if (first_launch) {
        /* Recorded before asking, so it is only ever offered once. */
        save_state(o->vid, o->pid, S_PAIR);
        printf("\nWelcome to HackTouchID.\n");
        if (ask("Set up your fingerprint step by step now? [Y/n]", 'Y') != 'Y') {
            printf("You can start it later with [W] or --stage-expo.\n\n");
            return;
        }
    }

    if (!o->sensor_name) {
        printf("\nNo supported fingerprint sensor was found. Run [D] Diagnose and open an issue\n"
               "on GitHub with the report.\n\n");
        return;
    }
    printf("\nSensor: %s (%04x:%04x)\n", o->sensor_name, o->vid, o->pid);
    if (!o->can_enroll) {
        printf("This sensor is detected, but it cannot enroll yet. Follow its GitHub issue\n"
               "for test builds.\n\n");
        return;
    }

    int total = 0;
    for (int s = S_PAIR; s < S_DONE; s++) total += applies(o, s);

    int start = load_state(o->vid, o->pid);
    if (start > S_PAIR) {
        printf("Last time you got as far as: %s.\n", STEP_NAME[start]);
        char a = ask("Continue from there? [Y/n]", 'Y');
        if (a == 'Q') return;
        if (a == 'N') start = S_PAIR;
    }

    int verified = 0, number = 0;
    for (int s = S_PAIR; s < S_DONE; s++) {
        if (!applies(o, s)) continue;
        number++;
        /* Deploy needs a Verify that passed in this run. */
        if (s < start && !(s == S_VERIFY && start == S_DEPLOY)) continue;
        save_state(o->vid, o->pid, s);
        char a;

        switch (s) {
        case S_PAIR:
            heading(number, total, "Pair", "Only for a sensor that was never set up. It replaces the pairing Windows\n"
                    "made. If you are not sure, skip it: Enroll sets up an unpaired sensor itself.");
            a = ask("Pair now? [y/N, q to quit]", 'N');
            if (a == 'Q') return;
            if (a == 'Y') o->pair();
            break;
        case S_CALIBRATE:
            heading(number, total, "Calibrate", "Teaches the sensor what an empty pad looks like. Keep your finger off it.");
            a = ask("Press Return to calibrate [s to skip, q to quit]:", 'Y');
            if (a == 'Q') return;
            if (a != 'S') o->calibrate();
            break;
        case S_ENROLL:
            heading(number, total, "Enroll", "Save one of your fingers.");
            a = ask("Press Return to enroll [s if already enrolled, q to quit]:", 'Y');
            if (a == 'Q') return;
            if (a != 'S') o->enroll();
            break;
        case S_VERIFY:
            heading(number, total, "Verify", "Check that the enrolled finger is recognised.");
            while (!verified) {
                a = ask("Press Return to verify [q to quit]:", 'Y');
                if (a == 'Q') {
                    printf("Run the walkthrough again to continue from here.\n\n");
                    return;
                }
                verified = o->verify();
                if (!verified) printf("Not verified yet. Try again, or quit and run Enroll once more.\n");
            }
            break;
        case S_DEPLOY:
            heading(number, total, "Deploy", "Installs the background service for unlocking.");
            a = ask("Press Return to deploy [s to skip, q to quit]:", 'Y');
            if (a == 'Q') return;
            if (a != 'S' && !o->deploy()) {
                printf("Deploy did not finish. Fix what it reported, then run the walkthrough again.\n\n");
                return;
            }
            break;
        case S_SETTINGS:
            heading(number, total, "Settings", "Adjust sounds, match strictness, sudo fingerprint and more.");
            a = ask("Open Settings now? [y/N]", 'N');
            if (a == 'Y') o->settings();
            break;
        default:
            break;
        }
    }
    save_state(o->vid, o->pid, S_DONE);
    printf("\nAll done. [W] or --stage-expo runs this again.\n\n");
}
