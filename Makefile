CROSS   := aarch64-linux-gnu-
CC      := $(CROSS)gcc
LD      := $(CROSS)ld
OBJCOPY := $(CROSS)objcopy
CFLAGS  := -ffreestanding -nostdlib -O2 -Wall -Wextra -mgeneral-regs-only
# テスト用：make SEED=0x1234... とすると、その種で起動アートを生成する
ifdef SEED
CFLAGS  += -DFORCE_SEED=$(SEED)
endif
# テスト用：make PANIC_TEST=1 で、起動3秒後にわざと例外を起こす
ifdef PANIC_TEST
CFLAGS  += -DPANIC_TEST
endif
# テスト用：make TEMP=66000 で、CPU温度を66.0°Cに固定する（ミリ°C指定）
ifdef TEMP
CFLAGS  += -DFORCE_TEMP=$(TEMP)
endif

OBJS := build/boot.o build/kernel.o build/display.o build/timer.o build/heap.o

all: build/kernel8.img

build/boot.o: boot/boot.S
	$(CC) $(CFLAGS) -c $< -o $@

build/kernel.o: src/kernel.c src/display.h src/timer.h src/heap.h
	$(CC) $(CFLAGS) -c $< -o $@

build/heap.o: src/heap.c src/heap.h
	$(CC) $(CFLAGS) -c $< -o $@

build/timer.o: src/timer.c src/timer.h
	$(CC) $(CFLAGS) -c $< -o $@

build/display.o: src/display.c src/display.h src/font8x8_basic.h
	$(CC) $(CFLAGS) -c $< -o $@

build/kernel.elf: $(OBJS) link.ld
	$(LD) -T link.ld -o $@ $(OBJS)

build/kernel8.img: build/kernel.elf
	$(OBJCOPY) -O binary $< $@

qemu: build/kernel8.img
	qemu-system-aarch64 -M raspi3b -kernel build/kernel8.img -serial stdio -display none

clean:
	rm -f build/*.o build/*.elf build/*.img

.PHONY: all qemu clean
