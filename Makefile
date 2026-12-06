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
# テスト用：make MMU_TEST=1 で、未マッピングのアドレスを触って例外を確認する
ifdef MMU_TEST
CFLAGS  += -DMMU_TEST
endif

OBJS := build/boot.o build/kernel.o build/display.o build/timer.o build/heap.o build/mmu.o build/sd.o build/fat.o build/uart.o build/exec.o build/sched.o build/pwm.o

all: build/kernel8.img

build/boot.o: boot/boot.S
	$(CC) $(CFLAGS) -c $< -o $@

build/mmu.o: src/mmu.c src/mmu.h
	$(CC) $(CFLAGS) -c $< -o $@

build/sd.o: src/sd.c src/sd.h
	$(CC) $(CFLAGS) -c $< -o $@

build/fat.o: src/fat.c src/fat.h src/sd.h
	$(CC) $(CFLAGS) -c $< -o $@

build/uart.o: src/uart.c src/uart.h
	$(CC) $(CFLAGS) -c $< -o $@

build/exec.o: src/exec.c src/exec.h src/uart.h
	$(CC) $(CFLAGS) -c $< -o $@

build/sched.o: src/sched.c src/sched.h src/timer.h src/heap.h
	$(CC) $(CFLAGS) -c $< -o $@

build/pwm.o: src/pwm.c src/pwm.h
	$(CC) $(CFLAGS) -c $< -o $@

# ユーザープログラム（EL0 で動く側）の例
user: build/RUN.ELF

build/RUN.ELF: user/hello.c user/link.ld
	$(CC) -nostdlib -static -T user/link.ld -o $@ user/hello.c

build/kernel.o: src/kernel.c src/display.h src/timer.h src/heap.h src/mmu.h src/sd.h src/fat.h src/uart.h src/exec.h src/sched.h src/pwm.h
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
