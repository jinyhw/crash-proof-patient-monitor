# Crash-Proof Patient Monitor - QNX SDP 8.0, x86_64 target.
#
# Usage (host):
#   source ~/qnx800/qnxsdp-env.sh
#   make            # builds everything into build/
#   make clean

CC      = qcc -Vgcc_ntox86_64
CFLAGS  = -Wall -Wextra -O2 -Icommon
BUILD   = build

DAEMONS = vitalsd alarmd displayd supervisord
TOOLS   = inject vitalscat

all: $(DAEMONS:%=$(BUILD)/%) $(TOOLS:%=$(BUILD)/%)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/vitalsd: src/vitalsd.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/vitalsd.c

$(BUILD)/alarmd: src/alarmd.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/alarmd.c

$(BUILD)/displayd: src/displayd.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/displayd.c

$(BUILD)/supervisord: src/supervisord.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/supervisord.c

$(BUILD)/inject: tools/inject.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/inject.c

$(BUILD)/vitalscat: tools/vitalscat.c common/monitor.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/vitalscat.c

clean:
	rm -rf $(BUILD)

.PHONY: all clean
