# Standalone PS4 FW 11.02 Auto Diagnostic Payload (Scene-Collective/ps4-payload-sdk)
LIBPS4 := $(PS4SDK)/libPS4

CC      := gcc
AS      := gcc
OBJCOPY := objcopy

ODIR    := build
SDIR    := source
IDIR    := $(LIBPS4)/include
LDIR    := $(LIBPS4)

CFLAGS  := -I$(IDIR) -Isource -Os -std=c11 -ffunction-sections -fno-builtin \
           -nostartfiles -nostdlib -Wall -Wextra -masm=intel -march=btver2 -mtune=btver2 \
           -m64 -mabi=sysv -mcmodel=small -fpie -fPIC
LFLAGS  := -Xlinker -T $(LIBPS4)/linker.x -Wl,--build-id=none -Wl,--gc-sections -L$(LDIR) -lPS4

CFILES  := $(wildcard $(SDIR)/*.c)
OBJS    := $(patsubst $(SDIR)/%.c, $(ODIR)/%.o, $(CFILES))

TARGET  := kbm_auto_diag.bin

all: $(TARGET)

$(TARGET): $(ODIR) $(OBJS)
	$(CC) $(LIBPS4)/crt0.s $(OBJS) -o temp.t $(CFLAGS) $(LFLAGS)
	$(OBJCOPY) -O binary temp.t $@
	rm -f temp.t

$(ODIR)/%.o: $(SDIR)/%.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(ODIR):
	mkdir -p $(ODIR)

.PHONY: clean
clean:
	rm -rf $(TARGET) $(ODIR) temp.t
