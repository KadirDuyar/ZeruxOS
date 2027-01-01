CC := gcc
LD := ld
OBJCOPY := objcopy
AS := nasm

# Mimari: kernel/arch/$(ARCH)/ (arayüz: include/arch.h). 64 bit: make ARCH=x86_64 run
ARCH ?= x86
CPU_x86    := -m32 -march=i686
CPU_x86_64 := -m64 -march=x86-64 -mno-red-zone -fno-asynchronous-unwind-tables
EMU_x86    := elf_i386
EMU_x86_64 := elf_x86_64
OBJ_x86    := elf32
OBJ_x86_64 := elf64
QEMU_BIN_x86    := qemu-system-i386
QEMU_BIN_x86_64 := qemu-system-x86_64
ifeq ($(CPU_$(ARCH)),)
$(error ARCH=$(ARCH): x86 ya da x86_64 olmali)
endif
QEMU := $(QEMU_BIN_$(ARCH))
export ARCH
# tools/test_*.py bunu okur (değerin arkasına açıklama yazılmaz: boşluk değere girer)
export ZERUX_QEMU := $(QEMU)

# Her .o ile birlikte başlık bağımlılıkları (.d) da üretilir: bir .h değişince
# onu kullanan dosyalar 'make clean' gerekmeden yeniden derlenir.
CFLAGS := -MMD -MP -ffreestanding -O2 -fno-omit-frame-pointer -Wall -Wextra -Wunused-function $(CPU_$(ARCH)) -mno-mmx -mno-sse -mno-sse2 -nostdlib -fno-stack-protector -fno-builtin -fno-pic -fno-pie -Iinclude -Ikernel/include -Ikernel/arch/$(ARCH)/include
LDFLAGS := -T kernel/linker.ld -m $(EMU_$(ARCH)) --no-undefined
ASFLAGS := -f bin

BUILD_DIR := build
# Mimari değişince eski nesne dosyaları kullanılmaz
ifneq ($(shell cat $(BUILD_DIR)/arch 2>/dev/null),$(ARCH))
$(shell mkdir -p $(BUILD_DIR); rm -f $(BUILD_DIR)/*.o $(BUILD_DIR)/*.d $(BUILD_DIR)/kernel.*; echo $(ARCH) > $(BUILD_DIR)/arch)
endif
BOOT_SRC := bootloader/boot.asm
BOOT2_SRC := bootloader/boot2.asm
BOOT_BIN := $(BUILD_DIR)/boot.bin
BOOT2_BIN := $(BUILD_DIR)/boot2.bin
LINKER_LD := kernel/linker.ld
DISK_IMAGE := zerux.img

# QEMU belleği. Örnek: make run MEM=128M,  make test TEST_MEM=256M
MEM      ?= 64M
TEST_MEM ?= 64M

# Çekirdek sayısı (hedef makine: 2 çekirdek / 4 iş parçacığı). Örnek: make test TEST_SMP=1
SMP      ?= 4
TEST_SMP ?= 4

# "make run" ile telnet: telnet 127.0.0.1 2323   (yalnızca bu bilgisayardan erişilir)
TELNET_PORT ?= 2323
# system hesabına parola koyar ve telneti açar: make run TELNET_LOGIN=system:parolam
# Boşsa telnet kapalıdır; ZeruX içinde Ayarlar > Uzak bağlantı açar.
TELNET_LOGIN ?=
# Parolasız, anahtarla uzaktan komut (tools/zx.py): make TELNET_KEY=~/.zerux/anahtar
# Anahtarı bilen system olur: bu imajı kimseye vermeyin.
TELNET_KEY ?=

# İmaja konacak müzik (Müzik uygulamasının klasörüne): make run MUSIC="a.mp3;b.wav"
MUSIC ?=
# İmaja konacak video (32 MB'lık diske sığmalı; büyüğünü USB belleğe koyun): make run VIDEO="film.avi"
# AVI'ye çevirmek için: ffmpeg -i film.mp4 -vf scale=640:-2 -c:v mjpeg -q:v 4 -c:a libmp3lame film.avi
VIDEO ?=
# İmaja ikinci bölüm olarak konacak Linux kök klasörü (ext2, ZeruX'ta /linux): make LINUX_ROOT=~/kok
# Firefox'lu kökü tools/firefox_kok.sh kurar
# Boyu kendiliğinden seçilir; elle: LINUX_MB=2048. Kali'de e2fsprogs (mke2fs) gerekir
LINUX_ROOT ?=
LINUX_MB   ?=

# Disk düzeni (sektör): 0 boot, 1-4 boot2, 5.. kernel, FAT_LBA.. FAT32 bölümü.
# FAT_LBA: fat32.c + boot.asm ile aynı olmalı. Kernel, FAT bölümüne kadar büyüyebilir (2043 sektör).
FAT_LBA    := 2048
KERNEL_MAX := 1046016

INFLATE_OBJ := $(BUILD_DIR)/inflate.o
PNG_OBJ     := $(BUILD_DIR)/png.o

ARCH_OBJS := $(patsubst kernel/arch/%,$(BUILD_DIR)/%.o,$(basename $(wildcard kernel/arch/$(ARCH)/*.c kernel/arch/$(ARCH)/*.asm)))

ALL_OBJS := $(ARCH_OBJS) \
	$(INFLATE_OBJ) $(PNG_OBJ) \
	$(BUILD_DIR)/kernel.o $(BUILD_DIR)/serial.o $(BUILD_DIR)/arch_ports.o $(BUILD_DIR)/isr.o \
	$(BUILD_DIR)/pic.o $(BUILD_DIR)/acpi.o $(BUILD_DIR)/smp.o $(BUILD_DIR)/pci.o $(BUILD_DIR)/rtc.o \
	$(BUILD_DIR)/vbe.o $(BUILD_DIR)/surface.o $(BUILD_DIR)/dirty_rect.o \
	$(BUILD_DIR)/framebuffer.o $(BUILD_DIR)/gfx2d.o $(BUILD_DIR)/mouse.o $(BUILD_DIR)/elf.o \
	$(BUILD_DIR)/blk.o $(BUILD_DIR)/disk.o $(BUILD_DIR)/ahci.o $(BUILD_DIR)/usb.o $(BUILD_DIR)/usb_hub.o $(BUILD_DIR)/usb_hid.o $(BUILD_DIR)/usb_msc.o \
	$(BUILD_DIR)/ehci.o $(BUILD_DIR)/uhci.o $(BUILD_DIR)/hda.o $(BUILD_DIR)/hda_codec.o $(BUILD_DIR)/pcm.o $(BUILD_DIR)/shm.o $(BUILD_DIR)/filemap.o $(BUILD_DIR)/epoll.o \
	$(BUILD_DIR)/rtl8139.o $(BUILD_DIR)/rtl8168.o $(BUILD_DIR)/net.o $(BUILD_DIR)/udp.o $(BUILD_DIR)/dhcp.o \
	$(BUILD_DIR)/dns.o $(BUILD_DIR)/tcp.o $(BUILD_DIR)/socket.o $(BUILD_DIR)/unix.o $(BUILD_DIR)/klog.o \
	$(BUILD_DIR)/firewall.o $(BUILD_DIR)/firewall_cfg.o $(BUILD_DIR)/irq.o $(BUILD_DIR)/timer.o \
	$(BUILD_DIR)/keyboard.o $(BUILD_DIR)/boot_info.o $(BUILD_DIR)/pmm.o $(BUILD_DIR)/vmm.o $(BUILD_DIR)/region.o \
	$(BUILD_DIR)/kheap.o $(BUILD_DIR)/fpu.o $(BUILD_DIR)/object.o $(BUILD_DIR)/kenv.o $(BUILD_DIR)/sync.o $(BUILD_DIR)/task.o \
	$(BUILD_DIR)/thread.o $(BUILD_DIR)/scheduler.o \
	$(BUILD_DIR)/syscall.o $(BUILD_DIR)/ata.o \
	$(BUILD_DIR)/vfs.o $(BUILD_DIR)/filelock.o $(BUILD_DIR)/devfs.o $(BUILD_DIR)/procfs.o $(BUILD_DIR)/linuxfs.o $(BUILD_DIR)/fat32.o $(BUILD_DIR)/ext2.o $(BUILD_DIR)/rootfs.o \
	$(BUILD_DIR)/userfs.o $(BUILD_DIR)/pipe.o \
	$(BUILD_DIR)/shell_core.o $(BUILD_DIR)/shell_parser.o $(BUILD_DIR)/shell_dispatch.o \
	$(BUILD_DIR)/cmd_sys.o $(BUILD_DIR)/cmd_task.o $(BUILD_DIR)/cmd_fs.o $(BUILD_DIR)/cmd_net.o \
	$(BUILD_DIR)/window.o $(BUILD_DIR)/gui_syscall.o $(BUILD_DIR)/splash.o \
	$(BUILD_DIR)/compositor.o $(BUILD_DIR)/tcp_timer.o $(BUILD_DIR)/wait.o $(BUILD_DIR)/events.o $(BUILD_DIR)/watchdog.o $(BUILD_DIR)/panic.o $(BUILD_DIR)/font.o $(BUILD_DIR)/services.o $(BUILD_DIR)/selftest_events.o $(BUILD_DIR)/selftest_linuxfs.o $(BUILD_DIR)/selftest_unix.o $(BUILD_DIR)/selftest_ext2.o $(BUILD_DIR)/selftest_watchdog.o $(BUILD_DIR)/selftest.o $(BUILD_DIR)/selftest_gui.o $(BUILD_DIR)/faultinject.o $(BUILD_DIR)/boot_cfg.o $(BUILD_DIR)/security.o $(BUILD_DIR)/random.o \
	$(BUILD_DIR)/bmp.o


.PHONY: check64 all clean run run-usb run-disk run-tap test test-ahci test-mem test-net test-lan test-fault test-usb test-ses test-konsol test-ekran test-video test-testall test-ext2 test-xbridge user_apps_build

all: $(DISK_IMAGE)

$(BOOT_BIN): $(BOOT_SRC) | $(BUILD_DIR)
	@echo "[AS]  $< --> $@"
	$(AS) $(ASFLAGS) $< -o $@

# Kernel'in gerçek boyu kadar sektör okunur
$(BOOT2_BIN): $(BOOT2_SRC) $(BUILD_DIR)/kernel.bin | $(BUILD_DIR)
	@echo "[AS]  $< --> $@"
	$(AS) $(ASFLAGS) -DKERNEL_SECTORS=$$(( ($$(wc -c < $(BUILD_DIR)/kernel.bin) + 511) / 512 )) $< -o $@

VPATH = kernel:kernel/arch:kernel/drivers:kernel/fs:kernel/mm:kernel/task:kernel/gui:kernel/net:kernel/tests:kernel/shell:kernel/commands:kernel/security

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	@echo "[CC]  $< --> $@"
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.asm | $(BUILD_DIR)
	@echo "[AS]  $< --> $@"
	$(AS) -f $(OBJ_$(ARCH)) $< -o $@

$(BUILD_DIR)/arch_ports.o: kernel/arch/ports.c | $(BUILD_DIR)
	@echo "[CC]  $< --> $@"
	$(CC) $(CFLAGS) -c $< -o $@

$(INFLATE_OBJ): kernel/drivers/inflate.c kernel/include/inflate.h | $(BUILD_DIR)
	@echo "[CC]  $< --> $@"
	$(CC) $(CFLAGS) -c $< -o $@

$(PNG_OBJ): kernel/drivers/png.c kernel/include/png.h kernel/include/inflate.h kernel/include/surface.h kernel/include/vfs.h kernel/include/kheap.h | $(BUILD_DIR)
	@echo "[CC]  $< --> $@"
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel.elf: $(ALL_OBJS) $(LINKER_LD) | $(BUILD_DIR)
	@echo "[LD]  kernel.elf --> $@"
	$(LD) $(LDFLAGS) $(ALL_OBJS) -o $@

$(BUILD_DIR)/kernel.bin: $(BUILD_DIR)/kernel.elf | $(BUILD_DIR)
	@echo "[OC]  $< --> $@"
	$(OBJCOPY) -O binary $< $@
	@size=$$(wc -c < $@); if [ $$size -gt $(KERNEL_MAX) ]; then \
		echo "HATA: kernel.bin $$size bayt; FAT bolumunden once en fazla $(KERNEL_MAX) bayt yer var."; \
		rm -f $@; exit 1; \
	fi; echo "[OK]  kernel.bin $$size / $(KERNEL_MAX) bayt"

$(DISK_IMAGE): $(BOOT_BIN) $(BOOT2_BIN) $(BUILD_DIR)/kernel.bin user_apps_build
	@echo "[DD]  Creating disk image: $(DISK_IMAGE)"
	dd if=/dev/zero      of=$(DISK_IMAGE) bs=512 count=2048            status=none
	dd if=$(BOOT_BIN)    of=$(DISK_IMAGE) bs=512 count=1  conv=notrunc status=none
	dd if=$(BOOT2_BIN)   of=$(DISK_IMAGE) bs=512 seek=1   conv=notrunc status=none
	dd if=$(BUILD_DIR)/kernel.bin  of=$(DISK_IMAGE) bs=512 seek=5   conv=notrunc status=none
	dd if=/dev/urandom   of=$(DISK_IMAGE) bs=1 seek=440 count=4 conv=notrunc status=none   # disk imzasi (disk.c)
	@if command -v python3 >/dev/null; then ZERUX_LOGIN="$(TELNET_LOGIN)" ZERUX_KEY="$(TELNET_KEY)" ZERUX_MUSIC="$(MUSIC)" ZERUX_VIDEO="$(VIDEO)" ZERUX_SAMPLES=1 python3 tools/mkfat32.py; \
	else ZERUX_LOGIN="$(TELNET_LOGIN)" ZERUX_KEY="$(TELNET_KEY)" ZERUX_MUSIC="$(MUSIC)" ZERUX_VIDEO="$(VIDEO)" ZERUX_SAMPLES=1 python tools/mkfat32.py; fi
	dd if=$(BUILD_DIR)/fat32_partition.img of=$(DISK_IMAGE) bs=512 seek=$(FAT_LBA) conv=notrunc status=none
	$(if $(LINUX_ROOT),python3 tools/mklinux.py $(DISK_IMAGE) $(LINUX_ROOT) $(LINUX_MB))

user_apps_build:
	$(MAKE) -C user_apps ARCH=$(ARCH)

# 64 bit hazırlığı: ortak kod işaretçiyi 32 bit tamsayıya sığdırmaya çalışırsa hata verir.
# kernel/arch/x86 32 bit donanım yapılarını kurar, denetlenmez. ARCH=x86 iken de 64 bit bozulmasın diye.
CHECK64  = $(CC) -m64 -fsyntax-only -ffreestanding -fno-builtin -Wall -Wextra -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=int-conversion \
	-Werror=incompatible-pointer-types -Werror=overflow -Werror=shift-count-overflow -Iinclude
check64:
	@$(CHECK64) -mno-sse -Ikernel/include -Ikernel/arch/x86_64/include $(shell find kernel -name '*.c' -not -path 'kernel/arch/x86/*')
	@$(CHECK64) -Iuser_apps/include $(shell find user_apps -name '*.c' -not -path '*/examples/*' -not -path 'user_apps/linux/*')
	@echo "[OK]  64 bit denetimi"

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(ARCH_OBJS): | $(BUILD_DIR)/$(ARCH)
$(BUILD_DIR)/$(ARCH):
	mkdir -p $@

# Her "make run" loglarını logs/<tarih_saat>/ klasörüne yazar (tools/run_logged.py)
LOG_DIR ?= logs

# QEMU zerux.img'nin kopyasını açar: sistem çalışırken yapılan "make" açık diski bozamaz
RUN_IMAGE = zerux-run.img
RUN_COPY  = cp -f $(DISK_IMAGE) $(RUN_IMAGE).yeni && mv -f $(RUN_IMAGE).yeni $(RUN_IMAGE)

# Diskin bağlandığı denetleyici: ide ya da ahci (hedef makine gibi SATA). Örnek: make run DISK=ahci
DISK ?= ide
QEMU_ide  =
QEMU_ahci = -machine q35
QEMU_usb  = -device usb-ehci,id=ehci -device usb-storage,bus=ehci.0,drive=sistem,bootindex=1
ifeq ($(filter $(DISK),ide ahci usb),)
$(error DISK=$(DISK): ide, ahci ya da usb olmali (usb: yalnizca make test))
endif

# Ses kartı. Bilgisayarda PulseAudio/PipeWire varsa hoparlörden duyulur. Örnek: make run SOUND=none, SOUND=alsa
SOUND ?= $(shell [ -S "$${XDG_RUNTIME_DIR:-/run/user/$$(id -u)}/pulse/native" ] && echo pa || echo none)
QEMU_SOUND = -audiodev $(1),id=ses -device intel-hda -device hda-output,audiodev=ses

QEMU_RUN = python3 tools/run_logged.py $(LOG_DIR) $(QEMU) $(QEMU_$(DISK)) -drive format=raw,file=$(RUN_IMAGE) -m $(MEM) -smp $(SMP) \
	-device VGA,vgamem_mb=16 -serial stdio -device rtl8139,netdev=n1 $(call QEMU_SOUND,$(SOUND))

# QEMU'nun kendi NAT ağı: ek kurulum ve root yetkisi gerekmez
run: $(DISK_IMAGE)
	@$(RUN_COPY)
	$(QEMU_RUN) -netdev user,id=n1,hostfwd=tcp:127.0.0.1:$(TELNET_PORT)-:23

# Diski yeniden oluşturmadan açar: önceki "make run"da değişen dosya ve ayarlar durur
run-disk:
	@test -f $(RUN_IMAGE) || { echo "$(RUN_IMAGE) yok: once 'make run'"; exit 1; }
	$(QEMU_RUN) -netdev user,id=n1,hostfwd=tcp:127.0.0.1:$(TELNET_PORT)-:23

# Takılı bir sanal USB bellekle (usb.img) açar. Bellek dosyası silinmez: içindekiler sonraki açılışta durur.
# Çalışırken QEMU penceresinde View -> compatmonitor0:
#   device_del bellek                                                belleği çeker
#   device_add usb-storage,bus=ehci.0,drive=usbdisk,id=bellek        geri takar
USB_IMAGE = usb.img
QEMU_USB  = -device ich9-usb-ehci1,id=ehci,multifunction=on,addr=1d.7 \
	-device ich9-usb-uhci1,masterbus=ehci.0,firstport=0,multifunction=on,addr=1d.0 \
	-device ich9-usb-uhci2,masterbus=ehci.0,firstport=2,multifunction=on,addr=1d.1 \
	-device ich9-usb-uhci3,masterbus=ehci.0,firstport=4,multifunction=on,addr=1d.2 \
	-blockdev driver=raw,node-name=usbdisk,file.driver=file,file.filename=$(USB_IMAGE) \
	-device usb-storage,bus=ehci.0,drive=usbdisk,id=bellek
$(USB_IMAGE):
	python3 tools/test_usb.py --bellek $@
run-usb: $(DISK_IMAGE) $(USB_IMAGE)
	@$(RUN_COPY)
	$(QEMU_RUN) -netdev user,id=n1,hostfwd=tcp:127.0.0.1:$(TELNET_PORT)-:23 $(QEMU_USB)

# Köprü ağı: önce tap0 arayüzünü sizin oluşturmanız gerekir
run-tap: $(DISK_IMAGE)
	@$(RUN_COPY)
	$(QEMU_RUN) -netdev tap,id=n1,ifname=tap0,script=no,downscript=no

clean:
	rm -rf $(BUILD_DIR) $(DISK_IMAGE) $(RUN_IMAGE) zerux-test.img zerux-net.img zerux-lan.img zerux-usb.img zerux-ahci.img zerux-ses.img zerux-ext2.img
	$(MAKE) -C user_apps clean

# =============================================================================
# make test — otomatik test (ekran gerekmez)
# =============================================================================
# Diskine cfg/boot.cfg içinde "test=1" yazılmış ayrı bir imajla QEMU'yu açar.
# Kernel önce kendi testlerini, ardından abitest.elf ve systest.elf'i
# çalıştırır ve başarısız test sayısını isa-debug-exit aygıtına yazar.
# Tam çıktı: build/test.log
comma        := ,
TEST_IMAGE   := zerux-test.img
# USB bellekte yüzlerce küçük dosya yavaştır; kernel de o zaman programlara 600 sn tanır (selftest.c)
TEST_TIMEOUT ?= $(if $(filter usb,$(DISK)),900,300)
# make test DISK=usb: hedef makinedeki gibi USB bellekten açılır; "usb-hata" testleri yalnızca burada çalışır
TEST_DRIVE   := $(if $(filter usb,$(DISK)),if=none$(comma)id=sistem$(comma))

test: check64 $(DISK_IMAGE)
	cp $(DISK_IMAGE) $(TEST_IMAGE)
	ZERUX_BOOT_CFG="test=1" python3 tools/mkfat32.py $(BUILD_DIR)/fat32_test.img > $(BUILD_DIR)/mkfat32_test.log
	dd if=$(BUILD_DIR)/fat32_test.img of=$(TEST_IMAGE) bs=512 seek=$(FAT_LBA) conv=notrunc status=none
	@rm -f $(BUILD_DIR)/test.log
	@echo "[TEST] QEMU calisiyor (en fazla $(TEST_TIMEOUT) sn)..."
	@timeout $(TEST_TIMEOUT) $(QEMU) $(QEMU_$(DISK)) -drive $(TEST_DRIVE)format=raw,file=$(TEST_IMAGE) -m $(TEST_MEM) -smp $(TEST_SMP) \
		-no-reboot -display none -monitor none -device VGA,vgamem_mb=16,xres=1024,yres=768 \
		-serial file:$(BUILD_DIR)/test.log -debugcon file:$(BUILD_DIR)/test-debug.log -netdev user,id=n1 -device rtl8139,netdev=n1 \
		-device isa-ide,id=ek,iobase=0x1e8,iobase2=0x3ee,irq=10 -device ide-hd,drive=ekdisk,bus=ek.0 \
		-drive if=none,id=ekdisk,format=raw,file=$(BUILD_DIR)/fat32_test.img \
		-device isa-debug-exit,iobase=0xf4,iosize=0x04 $(call QEMU_SOUND,none); \
	python3 tools/test_report.py $(BUILD_DIR)/test.log $$?

# =============================================================================
# make test-mem — aynı testler farklı RAM miktarlarıyla
# =============================================================================
# 6G hedef makinenin (Foxconn H55) belleğidir; QEMU bunu bu bilgisayardan ancak
# dokunuldukça alır. Yetmezse: make test-mem TEST_MEMS="256M 1G"
TEST_MEMS ?= 128M 256M 1G 6G

test-mem: $(DISK_IMAGE)
	@for m in $(TEST_MEMS); do \
		echo "=== RAM: $$m ==="; \
		if timeout 2 $(QEMU) -m $$m -S -display none -monitor none -serial none -nic none 2>&1 \
			| grep -q "cannot set up guest memory"; then \
			echo "[TEST] ATLANDI: bu bilgisayarda $$m bos bellek yok (ZeruX hatasi degil)"; continue; \
		fi; \
		$(MAKE) --no-print-directory test TEST_MEM=$$m; r=$$?; \
		cp -f $(BUILD_DIR)/test.log $(BUILD_DIR)/test-$$m.log 2>/dev/null; \
		[ $$r -eq 0 ] || exit $$r; \
	done

# =============================================================================
# make test-net — dışarıdan ağ testi
# =============================================================================
# QEMU'yu ekransız açar ve ZeruX'a bu bilgisayardan, sanal ağ kartı üzerinden
# bağlanır: telnet oturumu, standart FTP istemcisi (Python ftplib) ve kapalı olması
# gereken portlar. Tam çıktı: build/test-net.log, build/test-net-serial.log
NET_IMAGE := zerux-net.img

test-net: $(DISK_IMAGE)
	cp $(DISK_IMAGE) $(NET_IMAGE)
	python3 tools/test_net.py $(NET_IMAGE) $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-lan — ZeruX ve bu bilgisayar aynı yerel ağda (tap, DHCP)
# =============================================================================
# sudo gerekmez, bilgisayarın ağ ayarları değişmez. Çıktı: build/test-lan.log
test-lan: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-lan.img
	python3 tools/test_lan.py zerux-lan.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-usb — USB bellek, klavye, fare ve hub (QEMU EHCI + UHCI)
# =============================================================================
# sfdisk, mkfs.fat ve fsck.fat gerekir (dosfstools). Çıktı: build/test-usb*.log
# Tek yarısı: make test-usb USB=ehci  (ya da uhci)
USB ?=
test-usb: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-usb.img
	python3 tools/test_usb.py zerux-usb.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM) $(USB)

# =============================================================================
# make test-ahci — SATA (AHCI) diskler: sistem diskini seçme, veri, disk hataları
# =============================================================================
# fsck.fat gerekir (dosfstools). Çıktı: build/test-ahci*.log
# Bütün iç testler AHCI diskle: make test DISK=ahci
test-ahci: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-ahci.img
	python3 tools/test_ahci.py zerux-ahci.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-ext2 — Linux bölümü (/linux): e2fsck ve debugfs ile iki yönlü denetim, ani kapanma, bozuk bölümler
# =============================================================================
# e2fsprogs gerekir. Çıktı: build/test-ext2*.log. Üçte biri: make test-ext2 EXT2=blok (ya da disk, bozuk, linux)
EXT2 ?=
test-ext2: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-ext2.img
	python3 tools/test_ext2.py zerux-ext2.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM) $(EXT2)

# =============================================================================
# make test-konsol — seri konsolun parolası. Çıktı: build/test-konsol*.log
# =============================================================================
test-konsol: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-konsol.img
	python3 tools/test_konsol.py zerux-konsol.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-testall — gerçek makinede kullanılan "testall" komutu, dağıtılan imajla. Çıktı: build/test-testall*.log
# =============================================================================
test-testall: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-testall.img
	python3 tools/test_testall.py zerux-testall.img $(FAT_LBA) $(BUILD_DIR) 128M

# =============================================================================
# make test-ekran — panik ekranı, klavye ışıkları, fare tekerleği. Çıktı: build/test-ekran-*
# =============================================================================
test-ekran: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-ekran.img
	python3 tools/test_ekran.py zerux-ekran.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-xbridge — Linux penceresinin köprüsü; ZeruX açılmaz, bu bilgisayarın Xvfb'si kullanılır (64 bit)
test-xbridge: user_apps_build
	python3 tools/test_xbridge.py user_apps/bin/xbridge.elf

# make test-video — video: karelerin sırası ve hızı, ses, sarma, tam ekran. Çıktı: build/test-video*
# =============================================================================
test-video: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-video.img
	python3 tools/test_video.py zerux-video.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-ses — ses: kütüphane (bozuk dosyalar dahil), ALC662 modeli, QEMU'dan çıkan ses
# =============================================================================
# Hoparlörden ses çıkmaz: QEMU sesi dosyaya yazar. Çıktı: build/test-ses*.log
test-ses: $(DISK_IMAGE)
	cp $(DISK_IMAGE) zerux-ses.img
	python3 tools/test_ses.py zerux-ses.img $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM)

# =============================================================================
# make test-fault — dayaniklilik (hata enjeksiyonu) ve verim olcumu
# =============================================================================
# Tek senaryo: make test-fault FAULT=3   (9 = verim)
FAULT ?=
test-fault: $(DISK_IMAGE)
	python3 tools/test_fault.py $(DISK_IMAGE) $(FAT_LBA) $(BUILD_DIR) $(TEST_MEM) $(FAULT)

-include $(wildcard $(BUILD_DIR)/*.d $(BUILD_DIR)/$(ARCH)/*.d)
