/*
 * vitalscat - read one sample from /dev/vitals and print it.
 * The simplest possible resource-manager client (handy in the codelab).
 */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

#include "monitor.h"

int main(void)
{
    int fd = open("/dev/vitals", O_RDONLY);
    if (fd == -1) {
        perror("vitalscat: open /dev/vitals");
        return 1;
    }
    struct vitals_sample s;
    ssize_t n = read(fd, &s, sizeof(s));
    if (n != (ssize_t)sizeof(s)) {
        perror("vitalscat: read");
        return 1;
    }
    printf("sample #%u: HR %d bpm, SpO2 %d %%, Resp %d /min, BP %d/%d mmHg\n",
           s.seq, s.hr, s.spo2, s.resp, s.sys, s.dia);
    return 0;
}
