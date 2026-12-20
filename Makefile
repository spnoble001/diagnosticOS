.DELETE_ON_ERROR:
CFLAGS = -std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Os -g -pthread
KERNEL ?= /boot/vmlinuz-$(shell uname -r)
.PHONY: all check boot
all: build/diagnostics build/initramfs.cpio.gz

ENGINE = src/session.c src/events.c src/periph.c src/interactive.c src/correlate.c src/decision.c src/ui.c src/engine.c src/memcore.c src/ram.c src/cpu.c src/integrity.c src/storage.c src/storage_read.c src/smbios.c src/pcie.c src/audit.c src/power.c src/thermal.c src/telemetry.c src/profile.c src/export.c src/output.c
build/diagnostics: src/main.c $(ENGINE) $(wildcard src/*.h)
	mkdir -p build
	$(CC) $(CFLAGS) -static src/main.c $(ENGINE) -o $@

check: build/diagnostics
	$(CC) $(CFLAGS) -DCPU_TEST_HARNESS -static test.c $(ENGINE) -o build/test
	build/test
	build/diagnostics --ram

build/initramfs.cpio.gz: build/initramfs.cpio
	gzip -nc $< > $@

build/initramfs.cpio: build/diagnostics
	mkdir -p build/root/dev build/root/proc build/root/sys
	strip -o build/root/init $<
	cd build/root && printf '%s\n' dev proc sys init | cpio -o -H newc --owner=0:0 > ../initramfs.cpio

boot: all
	qemu-system-x86_64 -m 256 -nic none -display none -serial stdio -monitor none -kernel $(KERNEL) -initrd build/initramfs.cpio.gz -append 'console=ttyS0 quiet rdinit=/init'

VERSION_LTS := 6.12.123
SHA256_LTS := 392e4f76ff9c70efabf4dc6d35ed340934b8b8c58e1c02fe8e19c53d842d37d5
ARCHIVE := build/linux-$(VERSION_LTS).tar.xz
OVMF ?= /usr/share/edk2/ovmf/OVMF.stateless.fd
.PHONY: uefi boot-uefi verify
uefi: build/diagnostics-uefi.img

$(ARCHIVE):
	mkdir -p build
	curl -fL --retry 3 https://cdn.kernel.org/pub/linux/kernel/v6.x/$(notdir $@) -o $@.part
	echo "$(SHA256_LTS)  $@.part" | sha256sum -c -
	mv $@.part $@

build/linux/.source-$(VERSION_LTS): $(ARCHIVE)
	echo "$(SHA256_LTS)  $<" | sha256sum -c -
	rm -rf build/linux
	mkdir -p build/linux
	tar -xf $< --strip-components=1 -C build/linux
	touch $@

build/linux/.config: kernel/diagnostics.fragment build/linux/.source-$(VERSION_LTS) Makefile
	cp $< build/config.seed
	echo 'CONFIG_INITRAMFS_SOURCE="$(CURDIR)/build/uefi.cpio"' >> build/config.seed
	$(MAKE) -C build/linux ARCH=x86_64 KCONFIG_ALLCONFIG="$(CURDIR)/build/config.seed" allnoconfig
	@while read -r line; do case "$$line" in ""|\#*) continue;; esac; grep -Fxq "$$line" $@ || { echo "Missing $$line"; exit 1; }; done < build/config.seed

UEFI_CFLAGS = -std=c17 -ffreestanding -fno-stack-protector -fno-stack-check \
              -fno-asynchronous-unwind-tables -fshort-wchar -mno-red-zone -fPIC \
              -Wall -Wextra -Werror -Os
UEFI_SRCS = uefi/main.c uefi/runtime.c uefi/gop.c uefi/usb_export.c src/memcore.c
UEFI_OBJS = build/uefi/crt0.o $(patsubst %.c,build/uefi/%.o,$(notdir $(UEFI_SRCS)))
UEFI_TEST_OBJS = build/uefi-test/crt0.o $(patsubst %.c,build/uefi-test/%.o,$(notdir $(UEFI_SRCS)))

build/uefi/crt0.o: uefi/crt0.S
	mkdir -p build/uefi
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

build/uefi/memcore.o: src/memcore.c src/memcore.h
	mkdir -p build/uefi
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

build/uefi/%.o: uefi/%.c uefi/efi.h src/memcore.h src/session.h
	mkdir -p build/uefi
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

build/BOOTX64.EFI: $(UEFI_OBJS) uefi/efi.lds tools/mkpe.py tools/check_pe.py
	$(LD) -nostdlib -pie --no-dynamic-linker -Bsymbolic -z max-page-size=4096 \
	      -T uefi/efi.lds $(UEFI_OBJS) -o build/uefi_mem.elf
	objcopy -O binary build/uefi_mem.elf build/uefi_mem.bin
	python3 tools/mkpe.py build/uefi_mem.elf build/uefi_mem.bin $@
	python3 tools/check_pe.py $@ build/uefi_mem.elf

build/uefi-test/crt0.o: uefi/crt0.S
	mkdir -p build/uefi-test
	$(CC) $(UEFI_CFLAGS) -DUEFI_TEST_HARNESS -c $< -o $@

build/uefi-test/memcore.o: src/memcore.c src/memcore.h
	mkdir -p build/uefi-test
	$(CC) $(UEFI_CFLAGS) -DUEFI_TEST_HARNESS -c $< -o $@

build/uefi-test/%.o: uefi/%.c uefi/efi.h src/memcore.h src/session.h
	mkdir -p build/uefi-test
	$(CC) $(UEFI_CFLAGS) -DUEFI_TEST_HARNESS -c $< -o $@

build/BOOTX64_TEST.EFI: $(UEFI_TEST_OBJS) uefi/efi.lds tools/mkpe.py tools/check_pe.py
	$(LD) -nostdlib -pie --no-dynamic-linker -Bsymbolic -z max-page-size=4096 \
	      -T uefi/efi.lds $(UEFI_TEST_OBJS) -o build/uefi_mem_test.elf
	objcopy -O binary build/uefi_mem_test.elf build/uefi_mem_test.bin
	python3 tools/mkpe.py build/uefi_mem_test.elf build/uefi_mem_test.bin $@
	python3 tools/check_pe.py $@ build/uefi_mem_test.elf

build/LINUX.EFI: build/linux/.config build/uefi.cpio
	$(MAKE) -C build/linux ARCH=x86_64 KBUILD_BUILD_USER=diagnostics KBUILD_BUILD_HOST=localhost bzImage
	cmp build/uefi.cpio build/linux/usr/initramfs_inc_data
	cp build/linux/arch/x86/boot/bzImage $@

build/diagnostics-uefi.img: build/BOOTX64.EFI build/LINUX.EFI Makefile
	truncate -s 0 $@.tmp
	truncate -s 64M $@.tmp
	sgdisk -o -n 1:2048:+58M -t 1:ef00 -c 1:DiagnosticsOS \
	          -n 2:120832:+4M -t 2:0700 -c 2:DiagReports \
	          -u 2:D1A60500-0000-4000-8000-000000000001 $@.tmp
	mformat -i $@.tmp@@1M -T 118784 -H 2048 -c 1 -F -v DIAGOS ::
	mmd -i $@.tmp@@1M ::/EFI ::/EFI/BOOT ::/EFI/DIAGOS ::/firmware
	mcopy -i $@.tmp@@1M build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $@.tmp@@1M build/LINUX.EFI ::/EFI/DIAGOS/LINUX.EFI
	mformat -i $@.tmp@@59M -T 8192 -H 120832 -v DIAGREP ::
	mmd -i $@.tmp@@59M ::/reports
	mv $@.tmp $@

verify: uefi
	sgdisk -v build/diagnostics-uefi.img
	mtype -i build/diagnostics-uefi.img@@1M ::/EFI/BOOT/BOOTX64.EFI | cmp - build/BOOTX64.EFI
	mtype -i build/diagnostics-uefi.img@@1M ::/EFI/DIAGOS/LINUX.EFI | cmp - build/LINUX.EFI
	mdir -i build/diagnostics-uefi.img@@1M ::/firmware > /dev/null
	mdir -i build/diagnostics-uefi.img@@59M ::/reports > /dev/null

DIAG_VER := $(shell sed -n 's/^#define DIAG_VERSION "\(.*\)"/\1/p' src/session.h)
ISO_OUT := build/DiagnosticsOS-$(DIAG_VER).iso
.PHONY: iso smoke-iso
iso: $(ISO_OUT)

$(ISO_OUT): build/BOOTX64.EFI build/LINUX.EFI Makefile
	rm -rf build/iso-root build/efi-iso.img $@.tmp
	mkdir -p build/iso-root/EFI/BOOT build/iso-root/EFI/DIAGOS build/iso-root/boot
	truncate -s 24M build/efi-iso.img
	mformat -i build/efi-iso.img -T 49152 -v DIAGOS ::
	mmd -i build/efi-iso.img ::/EFI ::/EFI/BOOT ::/EFI/DIAGOS
	mcopy -i build/efi-iso.img build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i build/efi-iso.img build/LINUX.EFI ::/EFI/DIAGOS/LINUX.EFI
	cp build/BOOTX64.EFI build/iso-root/EFI/BOOT/BOOTX64.EFI
	cp build/LINUX.EFI build/iso-root/EFI/DIAGOS/LINUX.EFI
	cp build/efi-iso.img build/iso-root/boot/efiboot.img
	xorriso -as mkisofs \
	    -iso-level 3 \
	    -joliet -joliet-long \
	    -rational-rock \
	    -V "DIAGNOSTICSOS" \
	    -e boot/efiboot.img \
	    -no-emul-boot \
	    -isohybrid-gpt-basdat \
	    -o $@.tmp \
	    build/iso-root
	mv $@.tmp $@

smoke-iso: $(ISO_OUT)
	@echo "Booting UEFI ISO under OVMF"
	@rm -f build/serial-iso.log
	@sh -c 'timeout 80 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -cdrom "$(ISO_OUT)" \
	    -display none -monitor none -serial stdio -no-reboot > build/serial-iso.log & \
	    pid=$$!; \
	    for i in $$(seq 1 80); do \
	        if grep -Fq "Diagnostics complete" build/serial-iso.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "DiagnosticsOS UEFI Memory Engine $(DIAG_VER)" build/serial-iso.log
	grep -F 'Kernel: $(VERSION_LTS)' build/serial-iso.log
	grep -F 'Diagnostics complete' build/serial-iso.log

boot-uefi: build/diagnostics-uefi.img
	$(VM) -serial stdio -monitor none

VM = qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
     -device qemu-xhci -device usb-kbd \
     -drive if=none,id=usb,file=build/diagnostics-uefi.img,format=raw,readonly=on \
     -device usb-storage,drive=usb,bootindex=1
.PHONY: smoke
smoke: verify
	@echo "Booting OVMF with two simulated disks, no host disks"
	@rm -f build/serial.log
	@sh -c 'timeout 80 $(VM) -display none -monitor none -serial stdio -no-reboot \
	    -blockdev driver=null-co,node-name=nv,size=67108864,read-zeroes=on \
	    -device nvme,serial=diagtest,drive=nv \
	    -blockdev driver=null-co,node-name=sd,size=67108864,read-zeroes=on \
	    -device ide-hd,drive=sd,bus=ide.0 > build/serial.log & \
	    pid=$$!; \
	    for i in $$(seq 1 80); do \
	        if grep -Fq "Diagnostics complete" build/serial.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "Display: framebuffer" build/serial.log
	grep -F 'Kernel: $(VERSION_LTS)' build/serial.log
	grep -F 'Block device: nvme0n1' build/serial.log
	grep -F 'Block device: sda' build/serial.log
	grep -F "CPU PASS" build/serial.log
	grep -F "sda SMART PASS" build/serial.log
	grep -F "nvme0 SMART PASS" build/serial.log
	grep -F "Express: PASS" build/serial.log
	grep -F "Express score: 100/100" build/serial.log
	grep -F "SMBIOS RAM:" build/serial.log
	grep -F "Boot mode: UEFI" build/serial.log
	grep -F "ACPI MSDM:" build/serial.log
	grep -F "RAM upgrade:" build/serial.log
	grep -F "Storage upgrade: detected nvme=1 sata=1" build/serial.log
	grep -F "Multicore load:" build/serial.log
	grep -F "Baseline comparison: N/A" build/serial.log
	grep -F "Integrity: PASS | Wear: INCOMPLETE | Relative performance: N/A" build/serial.log
	grep -F "Disposition: MANUAL_REVIEW" build/serial.log
	grep -F "USB export: FAILED" build/serial.log
	grep -F 'RAM PASS' build/serial.log
	grep -F 'Diagnostics complete' build/serial.log

.PHONY: smoke-export
smoke-export: verify
	@echo "Booting OVMF with writable USB copy to verify report export and auto power-off"
	@cp build/diagnostics-uefi.img build/smoke-rw.img
	@rm -f build/serial-export.log
	@timeout 90 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-rw.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot \
	    -blockdev driver=null-co,node-name=nv,size=67108864,read-zeroes=on \
	    -device nvme,serial=diagtest,drive=nv \
	    -blockdev driver=null-co,node-name=sd,size=67108864,read-zeroes=on \
	    -device ide-hd,drive=sd,bus=ide.0 > build/serial-export.log
	grep -F "Disposition: MANUAL_REVIEW" build/serial-export.log
	grep -F "USB export: VERIFIED" build/serial-export.log
	grep -F "Automatic power off" build/serial-export.log
	mdir -b -i build/smoke-rw.img@@59M ::/reports | grep -F ".txt"
	mdir -b -i build/smoke-rw.img@@59M ::/reports | grep -F ".json"

.PHONY: smoke-memtest
smoke-memtest: verify build/BOOTX64_TEST.EFI
	@echo "1/6 Acceptance check: mismatch above 4 GiB (5 GiB VM, uncapped), Linux must NOT start"
	@cp build/diagnostics-uefi.img build/smoke-mem-high.img
	@mcopy -o -i build/smoke-mem-high.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=inject_high\n' | mcopy -o -i build/smoke-mem-high.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-high.log
	@sh -c 'timeout 60 qemu-system-x86_64 -machine q35 -cpu max -m 5120 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-mem-high.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-high.log & \
	    pid=$$!; \
	    for i in $$(seq 1 60); do \
	        if grep -Fq "UEFI_MEMTEST HALT:" build/mem-high.log 2>/dev/null; then sleep 2; break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: FAIL" build/mem-high.log
	grep -E "First mismatch: addr=0x0000000[1-9a-f][0-9a-f]{8} mask=0x0000000000000040" build/mem-high.log
	grep -F "UEFI_MEMTEST HALT: operator decision required (Linux not started)" build/mem-high.log
	! grep -F "Kernel: $(VERSION_LTS)" build/mem-high.log
	@echo "2/6 Acceptance check: simulated allocation failure -> INCOMPLETE"
	@cp build/diagnostics-uefi.img build/smoke-mem-alloc.img
	@mcopy -o -i build/smoke-mem-alloc.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=sim_alloc_fail\n' | mcopy -o -i build/smoke-mem-alloc.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-alloc.log
	@sh -c 'timeout 90 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-mem-alloc.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-alloc.log & \
	    pid=$$!; \
	    for i in $$(seq 1 90); do \
	        if grep -Fq "UEFI_MEMTEST HALT:" build/mem-alloc.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: INCOMPLETE" build/mem-alloc.log
	grep -F "Alloc fails: 1" build/mem-alloc.log
	@echo "3/6 Acceptance check: simulated interruption -> INCOMPLETE"
	@cp build/diagnostics-uefi.img build/smoke-mem-int.img
	@mcopy -o -i build/smoke-mem-int.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=sim_interrupt\n' | mcopy -o -i build/smoke-mem-int.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-int.log
	@sh -c 'timeout 60 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-mem-int.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-int.log & \
	    pid=$$!; \
	    for i in $$(seq 1 60); do \
	        if grep -Fq "UEFI_MEMTEST HALT:" build/mem-int.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: INCOMPLETE" build/mem-int.log
	grep -F "Interrupted: yes" build/mem-int.log
	@echo "4/6 Acceptance check: uncapped clean run exports memtest report and boots Linux"
	@cp build/diagnostics-uefi.img build/smoke-mem-pass.img
	@mcopy -o -i build/smoke-mem-pass.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=auto\n' | mcopy -o -i build/smoke-mem-pass.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-pass.log
	@sh -c 'timeout 120 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-mem-pass.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-pass.log & \
	    pid=$$!; \
	    for i in $$(seq 1 120); do \
	        if grep -Fq "Kernel: $(VERSION_LTS)" build/mem-pass.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: PASS" build/mem-pass.log
	grep -F "Eligible coverage: 100.00%" build/mem-pass.log
	grep -F "UEFI_MEMTEST USB export: VERIFIED" build/mem-pass.log
	grep -F "Kernel: $(VERSION_LTS)" build/mem-pass.log
	mdir -b -i build/smoke-mem-pass.img@@59M ::/reports | grep -F "memtest-001.txt"
	mdir -b -i build/smoke-mem-pass.img@@59M ::/reports | grep -F "memtest-001.json"
	@echo "5/6 Acceptance check: duplicate DiagnosticsOS USB rejected (no export, Linux halted)"
	@cp build/diagnostics-uefi.img build/smoke-mem-dup1.img
	@cp build/diagnostics-uefi.img build/smoke-mem-dup2.img
	@mcopy -o -i build/smoke-mem-dup1.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=auto\n' | mcopy -o -i build/smoke-mem-dup1.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-dup.log
	@sh -c 'timeout 120 qemu-system-x86_64 -machine q35 -cpu max -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb1,file=build/smoke-mem-dup1.img,format=raw \
	    -device usb-storage,drive=usb1,bootindex=1 \
	    -drive if=none,id=usb2,file=build/smoke-mem-dup2.img,format=raw \
	    -device usb-storage,drive=usb2 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-dup.log & \
	    pid=$$!; \
	    for i in $$(seq 1 120); do \
	        if grep -Fq "UEFI_MEMTEST HALT:" build/mem-dup.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: PASS" build/mem-dup.log
	grep -F "UEFI_MEMTEST USB export: FAILED (duplicate_diagnostics_usb_detected)" build/mem-dup.log
	grep -F "UEFI_MEMTEST HALT:" build/mem-dup.log
	! grep -F "Kernel: $(VERSION_LTS)" build/mem-dup.log
	@for img in build/smoke-mem-dup[12].img; do mdir -b -i "$$img"@@59M ::/reports > build/dup-files.log && test ! -s build/dup-files.log || exit 1; done
	@echo "6/6 Acceptance check: interruption without CLFLUSH -> INCOMPLETE"
	@cp build/diagnostics-uefi.img build/smoke-mem-noflush.img
	@mcopy -o -i build/smoke-mem-noflush.img@@1M build/BOOTX64_TEST.EFI ::/EFI/BOOT/BOOTX64.EFI
	@printf 'mode=sim_interrupt\n' | mcopy -o -i build/smoke-mem-noflush.img@@1M - ::/EFI/DIAGOS/MEMTEST.CFG
	@rm -f build/mem-noflush.log
	@sh -c 'timeout 60 qemu-system-x86_64 -machine q35 -cpu max,-clflush -m 256 -nic none -bios "$(OVMF)" \
	    -device qemu-xhci -device usb-kbd \
	    -drive if=none,id=usb,file=build/smoke-mem-noflush.img,format=raw \
	    -device usb-storage,drive=usb,bootindex=1 \
	    -display none -monitor none -serial stdio -no-reboot > build/mem-noflush.log & \
	    pid=$$!; \
	    for i in $$(seq 1 60); do \
	        if grep -Fq "UEFI_MEMTEST HALT:" build/mem-noflush.log 2>/dev/null; then break; fi; \
	        kill -0 $$pid 2>/dev/null || break; \
	        sleep 1; \
	    done; \
	    kill $$pid 2>/dev/null || true; \
	    wait $$pid 2>/dev/null || true'
	grep -F "UEFI_MEMTEST Result: INCOMPLETE" build/mem-noflush.log
	grep -F "Interrupted: yes" build/mem-noflush.log
	grep -F "Cache mode: fence only" build/mem-noflush.log
	grep -F "UEFI_MEMTEST HALT:" build/mem-noflush.log

# The fault-injecting /init is loaded only by the dedicated QEMU test.
build/cpu-fault.cpio: src/main.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -DCPU_TEST_HARNESS -DCPU_QEMU_FAULT -static -s src/main.c $(ENGINE) -o build/cpu-fault-init
	printf 'file /init build/cpu-fault-init 0755 0 0\n' > build/cpu-fault.list
	build/gen_init_cpio build/cpu-fault.list > $@

.PHONY: smoke-cpu
smoke-cpu: verify build/cpu-fault.cpio
	python3 tools/check_cpu.py "$(OVMF)"

.PHONY: smoke-storage
smoke-storage: verify
	python3 tools/check_storage.py "$(OVMF)"

.PHONY: release matrix stage-firmware
release: check smoke smoke-export smoke-memtest smoke-cpu smoke-storage smoke-telemetry smoke-pcie smoke-correlate smoke-decision smoke-periph smoke-interactive
	python3 tools/check_session.py "$(OVMF)"
	python3 tools/check_release.py build
	python3 tools/check_calibration.py
	cd build && sha256sum diagnostics-uefi.img BOOTX64.EFI LINUX.EFI > SHA256SUMS
	cd build && sha256sum -c SHA256SUMS
	cat build/SHA256SUMS

stage-firmware: build/diagnostics-uefi.img
	./tools/stage_firmware.sh build/diagnostics-uefi.img $(FW_ARGS)

matrix:
	@test -n "$(REPORTS)" || { echo "Usage: make matrix REPORTS=/path/to/DIAGREP/reports"; exit 2; }
	python3 tools/collect_reports.py --matrix "$(REPORTS)"

build/gen_init_cpio: build/linux/.source-$(VERSION_LTS)
	$(CC) -O2 build/linux/usr/gen_init_cpio.c -o $@

build/uefi.cpio: kernel/initramfs.list build/gen_init_cpio build/initramfs.cpio profiles/reference.tsv
	build/gen_init_cpio $< > $@

# Synthetic telemetry lives only in this replacement initramfs.
build/trace-test.cpio: tools/telemetry_init.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -Isrc -DTRACE_TEST -static -s tools/telemetry_init.c $(ENGINE) -o build/trace-test-init
	printf 'file /init build/trace-test-init 0755 0 0\n' > build/trace-test.list
	build/gen_init_cpio build/trace-test.list > $@

.PHONY: smoke-telemetry
smoke-telemetry: verify build/trace-test.cpio
	python3 tools/check_telemetry.py

# Synthetic PCIe / Bus fault scenarios live only in this isolated initramfs.
build/pcie-test.cpio: tools/pcie_init.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -Isrc -DBUS_TEST -static -s tools/pcie_init.c $(ENGINE) -o build/pcie-test-init
	printf 'file /init build/pcie-test-init 0755 0 0\n' > build/pcie-test.list
	build/gen_init_cpio build/pcie-test.list > $@

.PHONY: smoke-pcie
smoke-pcie: verify build/pcie-test.cpio
	python3 tools/check_pcie.py "$(OVMF)"

# Cross-component correlation QEMU test initramfs.
build/correlate-test.cpio: tools/correlate_init.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -Isrc -static -s tools/correlate_init.c $(ENGINE) -o build/correlate-test-init
	printf 'file /init build/correlate-test-init 0755 0 0\n' > build/correlate-test.list
	build/gen_init_cpio build/correlate-test.list > $@

.PHONY: smoke-correlate
smoke-correlate: verify build/correlate-test.cpio
	python3 tools/check_correlate.py

# Diagnostic Decision Engine QEMU test initramfs.
build/decision-test.cpio: tools/decision_init.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -Isrc -static -s tools/decision_init.c $(ENGINE) -o build/decision-test-init
	printf 'file /init build/decision-test-init 0755 0 0\n' > build/decision-test.list
	build/gen_init_cpio build/decision-test.list > $@

.PHONY: smoke-decision
smoke-decision: verify build/decision-test.cpio
	python3 tools/check_decision.py

# Peripheral, Network & External Firmware Engine QEMU test initramfs.
build/periph-test.cpio: tools/periph_init.c $(ENGINE) $(wildcard src/*.h) build/gen_init_cpio
	$(CC) $(CFLAGS) -Isrc -static -s tools/periph_init.c $(ENGINE) -o build/periph-test-init
	printf 'file /init build/periph-test-init 0755 0 0\n' > build/periph-test.list
	build/gen_init_cpio build/periph-test.list > $@

.PHONY: smoke-periph smoke-interactive
smoke-periph: verify build/periph-test.cpio
	python3 tools/check_periph.py "$(OVMF)"

smoke-interactive: verify
	python3 tools/check_interactive.py "$(OVMF)"
