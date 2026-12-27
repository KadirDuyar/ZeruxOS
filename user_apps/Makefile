CC = gcc
LD = ld
AS = nasm
AR = ar

CFLAGS = -MMD -MP -m32 -march=i686 -mno-mmx -mno-sse -mno-sse2 -ffreestanding -O2 -Wall -Wextra -Iinclude -I../include -fno-pie -fno-pic -fno-stack-protector -fno-builtin
LDFLAGS = -m elf_i386 -T linker.ld -nostdlib
ASFLAGS = -f elf32

LIBC_OBJS = libc/crt0.o libc/syscalls.o libc/stdio.o libc/string.o libc/env.o libc/malloc.o libc/zwin.o libc/kctl.o libc/lang.o

# Ağ kütüphanesi (DNS, HTTP): arşiv olduğu için yalnızca kullanan programa eklenir
NET_LIB = libc/libznet.a
# Dosya işlemleri (gezgin ve masaüstü), çıktı yönlendirme ve Tab ile tamamlama (terminal ve telnetd)
FILE_LIB = libc/libfiles.a
# Ağ ve ses durumu, genel ses düzeyi (/live/netstats, /live/sound)
SYS_LIB = libc/libsysinfo.a
# Kullanıcı hesapları, parola özeti, uzaktan giriş
ACC_LIB = libc/libhesap.a
# Arayüz kütüphanesi (tema, widget, PNG/JPEG/BMP, Türkçe yazı tipi)
UI_LIB  = libzui/libzui.a
UI_OBJS = libzui/zui.o libzui/widget.o libzui/button.o libzui/menu.o libzui/titlebar.o libzui/theme.o libzui/text.o libzui/image.o libzui/pngsave.o libzui/jpeg.o libzui/zjpeg.o

# Ses kütüphanesi (WAV/MP3 çözücü, karıştırıcı, sistem sesleri, oynatıcı)
SND_LIB  = libsound/libsound.a
SND_OBJS = libsound/zs_wav.o libsound/zs_mp3.o libsound/zs_mix.o libsound/zs_sfx.o libsound/zs_play.o

# ZXAPI Core Objects
API_SRCS = $(wildcard api/core/*.c) $(wildcard api/memory/*.c) $(wildcard api/process/*.c) $(wildcard api/ipc/*.c) $(wildcard api/io/*.c) $(wildcard api/gui/*.c) $(wildcard api/network/transport/*.c) $(wildcard api/system/*.c)
API_OBJS = $(API_SRCS:.c=.o)

# Program iki biçimde olabilir; ikisi de bin/<ad>.elf üretir ve imaja kendiliğinden girer:
#   bin/<ad>.c        tek dosyalık program
#   apps/<ad>/*.c     çok dosyalı uygulama (dosyalar yalnızca o programa bağlanır)
APP_DIRS := $(patsubst apps/%/,%,$(sort $(dir $(wildcard apps/*/*.c))))
APPS := $(patsubst %.c,%.elf,$(wildcard bin/*.c)) $(APP_DIRS:%=bin/%.elf)

.SECONDARY:

all: $(APPS)
	@echo "Built $(words $(APPS)) user-space app(s): $(APPS)"

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

libc/%.o: libc/%.asm
	$(AS) $(ASFLAGS) $< -o $@

$(NET_LIB): libc/resolv.o libc/http.o
	rm -f $@
	$(AR) rcs $@ $^

$(FILE_LIB): libc/files.o libc/redir.o libc/complete.o
	rm -f $@
	$(AR) rcs $@ $^

$(SYS_LIB): libc/sysinfo.o
	rm -f $@
	$(AR) rcs $@ $^

$(ACC_LIB): libc/hesap.o libc/sha256.o
	rm -f $@
	$(AR) rcs $@ $^

$(UI_LIB): $(UI_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

$(SND_LIB): $(SND_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

RUNTIME := $(LIBC_OBJS) $(API_OBJS) $(NET_LIB) $(FILE_LIB) $(SYS_LIB) $(ACC_LIB) $(UI_LIB) $(SND_LIB) linker.ld

bin/%.elf: bin/%.o $(RUNTIME)
	$(LD) $(LDFLAGS) $(LIBC_OBJS) $(API_OBJS) $< $(UI_LIB) $(SND_LIB) $(SYS_LIB) $(ACC_LIB) $(FILE_LIB) $(NET_LIB) -o $@

define APP_RULE
bin/$(1).elf: $(patsubst %.c,%.o,$(wildcard apps/$(1)/*.c)) $(RUNTIME)
	$$(LD) $$(LDFLAGS) $$(LIBC_OBJS) $$(API_OBJS) $$(filter apps/%,$$^) $$(UI_LIB) $$(SND_LIB) $$(SYS_LIB) $$(ACC_LIB) $$(FILE_LIB) $$(NET_LIB) -o $$@
endef
$(foreach a,$(APP_DIRS),$(eval $(call APP_RULE,$(a))))

clean:
	rm -f apps/*/*.o apps/*/*.d libc/*.a libc/*.d libzui/*.a libzui/*.d libzui/*.o libsound/*.a libsound/*.d libsound/*.o bin/*.d api/*/*.d api/*/*/*.d libc/*.o bin/*.o bin/*.elf api/core/*.o api/memory/*.o api/process/*.o api/ipc/*.o api/io/*.o api/gui/*.o api/network/transport/*.o api/system/*.o

-include $(wildcard libc/*.d libzui/*.d libsound/*.d bin/*.d apps/*/*.d api/*/*.d api/*/*/*.d)
