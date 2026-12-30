# tapebox: an audio recorder for calls on PipeWire (microphone + call + other sounds, a mixer, files).
# Strict rules: strict.mk.
#   make / make check / make install PREFIX=... / make install-flat DEST=dir   (BUILD=dir for the objects)
#   the graphical window (gui/, Python + GTK 4) is installed with the rest; it is optional at run time
#   make WERROR=1 : every warning is an error (what CI runs)
#   make check SANITIZE= : the same tests without ASan and UBSan (slow machines, package builds)
#   CC, PKG_CONFIG, CPPFLAGS, CFLAGS and LDFLAGS from the environment or the command line are used: the flags come
#   after this file's own, so a distribution's choices win. The full command lines are always printed.
#   make SCRIBE= : without the transcriber;  make VOICE= : the transcriber without the speaker model
HERE := $(dir $(realpath $(lastword $(MAKEFILE_LIST))))
# strict.mk says gcc (its warnings are gcc's); a compiler somebody asked for goes before that
ASKED_CC := $(if $(filter default undefined,$(origin CC)),,$(CC))
include $(HERE)strict.mk
ifneq ($(ASKED_CC),)
CC := $(ASKED_CC)
endif
PKG_CONFIG ?= pkg-config
CPPFLAGS ?=
CFLAGS ?=
LDFLAGS ?=
# Warnings stop the build only with WERROR=1 (development and CI): another compiler version warns about
# other things, and that must not keep anybody from building a release. The same for the slow -fanalyzer.
WERROR ?=
ifeq ($(WERROR),)
STRICT_CFLAGS := $(filter-out -Werror -fanalyzer,$(STRICT_CFLAGS))
endif
# hardening that exists on some processors only: kept where this compiler knows it for its target
cc-option = $(if $(filter ok,$(shell $(CC) -Werror $(1) -x c -c /dev/null -o /dev/null 2>/dev/null && echo ok)),$(1))
STRICT_CFLAGS := $(filter-out -fcf-protection -fstack-clash-protection,$(STRICT_CFLAGS)) \
    $(call cc-option,-fcf-protection) $(call cc-option,-fstack-clash-protection)
# a _FORTIFY_SOURCE level given from outside replaces ours (two different ones are a warning per file)
ifneq ($(findstring _FORTIFY_SOURCE,$(CPPFLAGS) $(CFLAGS)),)
STRICT_CFLAGS := $(filter-out -D_FORTIFY_SOURCE=%,$(STRICT_CFLAGS))
endif

BUILD ?= $(HERE)build
DEST ?= $(HOME)/.local/lib/tapebox
PREFIX ?= /usr/local
DESTDIR ?=
VERSION := $(shell cat $(HERE)VERSION)
PKGS := libpipewire-0.3 sndfile
# The transcriber (tapebox-scribe: `tapebox transcribe`) is a program of its own, so that the recorder
# stays small: built when whisper.cpp (1.9.2 or newer) and libsamplerate are installed, and with the speaker model
# (the voices inside one file told apart) when onnxruntime is too. SCRIBE= / VOICE= turn them off.
# Fedora's whisper.cpp comes without whisper.pc: when pkg-config has never heard of whisper, a test link decides.
# The function it calls is one we use, and it is new in 1.9.2.
WHISPER_PLAIN_LIBS := -lwhisper -lggml -lggml-base
WHISPER_PLAIN = $(shell $(PKG_CONFIG) --exists whisper || \
    { echo 'int main(void) { return whisper_full_n_vad_segments(0); }' | \
      $(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -include whisper.h -x c - $(WHISPER_PLAIN_LIBS) -o /dev/null 2>/dev/null && echo yes; })
SCRIBE ?= $(shell $(PKG_CONFIG) --exists samplerate && \
    { $(PKG_CONFIG) --exists 'whisper >= 1.9.2' || test -n "$(WHISPER_PLAIN)"; } && echo yes)
VOICE ?= $(if $(SCRIBE),$(shell $(PKG_CONFIG) --exists libonnxruntime && echo yes))
WHISPER_PC := $(if $(SCRIBE),$(shell $(PKG_CONFIG) --exists whisper && echo whisper))
SCRIBE_PKGS := $(if $(SCRIBE),$(WHISPER_PC) samplerate sndfile $(if $(VOICE),libonnxruntime))
# the libraries' headers are theirs to fix: system headers, so every strict warning stays on our own code
PKG_CFLAGS := $(patsubst -I%,-isystem %,$(shell $(PKG_CONFIG) --cflags $(PKGS) $(SCRIBE_PKGS)))
PKG_LIBS := $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm -lpthread
SCRIBE_LIBS := $(if $(SCRIBE),$(shell $(PKG_CONFIG) --libs $(SCRIBE_PKGS)) $(if $(WHISPER_PC),,$(WHISPER_PLAIN_LIBS)) -lm -lpthread)
TB_CFLAGS := $(STRICT_CFLAGS) -I$(HERE)src -I$(HERE)tests $(PKG_CFLAGS) $(if $(VOICE),-DTB_HAVE_VOICE) -DTAPEBOX_VERSION='"$(VERSION)"'
# what every compile and every link ends with: the flags from outside, after ours
ENV_CFLAGS = $(CPPFLAGS) $(CFLAGS)
ENV_LDFLAGS = $(CFLAGS) $(LDFLAGS)
# the small generator below runs on the machine that builds: another compiler than CC when that is a cross compiler
CC_FOR_BUILD ?= $(CC)
EMBED_FLAGS = $(filter-out -fcf-protection -fstack-clash-protection,$(STRICT_CFLAGS)) $(STRICT_LDFLAGS) \
    $(if $(filter-out $(CC),$(CC_FOR_BUILD)),$(CPPFLAGS_FOR_BUILD) $(CFLAGS_FOR_BUILD) $(LDFLAGS_FOR_BUILD),$(ENV_CFLAGS) $(LDFLAGS))
# the tests' build: ASan and UBSan, in a directory of its own (without them in another)
SANITIZE ?= 1
TEST_FLAGS := $(if $(SANITIZE),$(SAN_FLAGS),-fno-analyzer)
# every link says PIE in full, and takes only the libraries it calls (whisper.pc names ggml's as well)
LINK_FLAGS := -fPIE $(STRICT_LDFLAGS) -Wl,--as-needed
TEST_LINK := $(if $(SANITIZE),,$(LINK_FLAGS))
T := $(BUILD)/$(if $(SANITIZE),san,plain)

MODULES := util conf ring mixer route names files resample writer status paths engine conn client bar transcript jread subs share sharehtml
# the terminal UI's modules (tapebox-ui is linked from these once it exists) and their tests
UI_MODULES := term tinput tty kids uilink conn util conf jread uimodel recs transcript cassette uiview uiview_mixer uiview_lists uiview_res uiio uires logo uilayout
# playback: its own pipewire user, so only the tests and helpers that need it link these
PLAY_MODULES := util ring play
# tapebox-ui: the UI's modules, the player's and the program's own files
UIAPP_MODULES := $(UI_MODULES) paths ring play ui uiact uirecs
SCRIBE_MODULES := util conf paths conn audio jread transcript cluster known chunk gaps $(if $(VOICE),fbank voice)
PROGRAMS := tapebox tapebox-ui $(if $(SCRIBE),tapebox-scribe)
TESTS := test_util test_conf test_mixer test_route test_files test_status test_bar test_subs test_share test_sharehtml test_resample
UI_TESTS := test_term test_tinput test_tty test_kids test_link test_uimodel test_recs test_uiview test_uiio test_uires test_logo test_uilayout
SCRIBE_TESTS := $(if $(SCRIBE),test_jread test_transcript test_cluster test_audio test_chunk test_gaps $(if $(VOICE),test_fbank))
PLAY_TESTS := test_play
HELPERS := tonegen measure
PLAY_HELPERS := playit
SCRIBE_HELPERS := $(if $(SCRIBE),splice)

.PHONY: all check check-gui check-live install install-flat clean
all: $(PROGRAMS:%=$(BUILD)/%)
	@$(if $(SCRIBE),true,echo "tapebox: built without transcription (it needs whisper.cpp 1.9.2 or newer and libsamplerate)")

$(BUILD) $(T):
	mkdir -p $@

$(BUILD)/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(HERE)VERSION | $(BUILD)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) -c $< -o $@

# the web player (share/player.*) goes into the program as C arrays, made by our own small generator
WEB := $(HERE)share/player.html $(HERE)share/player.css $(HERE)share/player.js
$(BUILD)/embed: $(HERE)share/embed.c | $(BUILD)
	$(CC_FOR_BUILD) $(EMBED_FLAGS) $< -o $@
$(BUILD)/gen/shareweb.c: $(WEB) $(BUILD)/embed
	mkdir -p $(BUILD)/gen
	$(BUILD)/embed $@ tb_web_html $(HERE)share/player.html tb_web_css $(HERE)share/player.css tb_web_js $(HERE)share/player.js
$(BUILD)/shareweb.o: $(BUILD)/gen/shareweb.c $(HERE)src/shareweb.h
	$(CC) $(GENERATED_CFLAGS) $(ENV_CFLAGS) -I$(HERE)src -c $< -o $@
$(T)/shareweb.o: $(BUILD)/gen/shareweb.c $(HERE)src/shareweb.h | $(T)
	$(CC) $(GENERATED_CFLAGS) $(ENV_CFLAGS) $(TEST_FLAGS) -I$(HERE)src -c $< -o $@

$(BUILD)/tapebox: $(BUILD)/tapebox.o $(MODULES:%=$(BUILD)/%.o) $(BUILD)/shareweb.o
	$(CC) $(LINK_FLAGS) $(ENV_LDFLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/tapebox-ui: $(UIAPP_MODULES:%=$(BUILD)/%.o)
	$(CC) $(LINK_FLAGS) $(ENV_LDFLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/tapebox-scribe: $(BUILD)/scribe.o $(BUILD)/follow.o $(SCRIBE_MODULES:%=$(BUILD)/%.o)
	$(CC) $(LINK_FLAGS) $(ENV_LDFLAGS) $^ $(SCRIBE_LIBS) -o $@

# the follower's fault hook (TAPEBOX_TEST_LIVE_FAIL) exists in the tests' build only
$(T)/follow.o: TB_CFLAGS += -DTB_TEST_HOOKS
$(T)/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(HERE)VERSION | $(T)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_FLAGS) -c $< -o $@
$(T)/tapebox: $(T)/tapebox.o $(MODULES:%=$(T)/%.o) $(T)/shareweb.o
	$(CC) $(TEST_LINK) $(ENV_LDFLAGS) $(TEST_FLAGS) $^ $(PKG_LIBS) -o $@
$(T)/tapebox-ui: $(UIAPP_MODULES:%=$(T)/%.o)
	$(CC) $(TEST_LINK) $(ENV_LDFLAGS) $(TEST_FLAGS) $^ $(PKG_LIBS) -o $@
$(T)/tapebox-scribe: $(T)/scribe.o $(T)/follow.o $(SCRIBE_MODULES:%=$(T)/%.o)
	$(CC) $(TEST_LINK) $(ENV_LDFLAGS) $(TEST_FLAGS) $^ $(SCRIBE_LIBS) -o $@
$(SCRIBE_TESTS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(SCRIBE_MODULES:%=$(T)/%.o)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $(filter %.c %.o,$^) $(SCRIBE_LIBS) -o $@
$(UI_TESTS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(UI_MODULES:%=$(T)/%.o)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) -DTB_TEST_DATA='"$(HERE)tests/data"' $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $(filter %.c %.o,$^) -lm -o $@
$(PLAY_TESTS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(PLAY_MODULES:%=$(T)/%.o)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
# the end-to-end test's player: plays a file through the playback module the way the UI drives it
$(PLAY_HELPERS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c $(PLAY_MODULES:%=$(T)/%.o)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
$(T)/test_%: $(HERE)tests/test_%.c $(wildcard $(HERE)tests/*.h) $(MODULES:%=$(T)/%.o) $(T)/shareweb.o
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) -DTB_TEST_DATA='"$(HERE)tests/data"' $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
# the end-to-end test's fake microphone / apps and its file measuring tool
$(HELPERS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c | $(T)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $< $(PKG_LIBS) -o $@
# the transcriber's test builds its recordings out of the speech in tests/data with this
$(SCRIBE_HELPERS:%=$(T)/%): $(T)/%: $(HERE)tests/%.c | $(T)
	$(CC) $(TB_CFLAGS) $(ENV_CFLAGS) $(TEST_LINK) $(LDFLAGS) $(TEST_FLAGS) $< $(SCRIBE_LIBS) -o $@

# unit tests, then the end-to-end tests: the sanitized program on a PipeWire of its own (a private
# daemon in a scratch directory, no devices, no session manager): never the user's sound. The
# transcriber's (tests/scribe.sh) writes down real speech on the processor with Whisper's smallest
# model; it says so and passes when the models are not there (TAPEBOX_MODELS, scripts/tapebox-models).
# tests/live.sh: the same for the transcriber that follows a recording while it is made; tests/livepw.sh:
# the whole chain (engine, follower, final pass) on a private PipeWire, a fake microphone saying real speech.
# leak reports that live inside libpipewire (see tests/lsan.supp) are not ours: suppressed, everything else reports
export LSAN_OPTIONS := suppressions=$(HERE)tests/lsan.supp
check: $(TESTS:%=$(T)/%) $(UI_TESTS:%=$(T)/%) $(PLAY_TESTS:%=$(T)/%) $(PLAY_HELPERS:%=$(T)/%) $(SCRIBE_TESTS:%=$(T)/%) $(PROGRAMS:%=$(T)/%) \
       $(HELPERS:%=$(T)/%) $(SCRIBE_HELPERS:%=$(T)/%)
	@for t in $(TESTS) $(UI_TESTS) $(PLAY_TESTS) $(SCRIBE_TESTS); do nice $(T)/$$t || exit 1; done
	@TAPEBOX_BIN=$(T)/tapebox TAPEBOX_TEST_BIN=$(T) nice $(HERE)tests/e2e.sh
	@TAPEBOX_BIN=$(T)/tapebox nice $(HERE)tests/share.sh
	@nice python3 -I $(HERE)tests/uifix.py $(T) $(T)
	@$(if $(SCRIBE),TAPEBOX_BIN=$(T)/tapebox TAPEBOX_TEST_BIN=$(T) nice $(HERE)tests/scribe.sh,echo "tapebox: built without the transcriber (whisper.cpp 1.9.2 or newer, or libsamplerate, is not installed)")
	@$(if $(SCRIBE),TAPEBOX_BIN=$(T)/tapebox TAPEBOX_TEST_BIN=$(T) nice $(HERE)tests/live.sh,true)
	@$(if $(SCRIBE),TAPEBOX_BIN=$(T)/tapebox TAPEBOX_TEST_BIN=$(T) nice $(HERE)tests/livepw.sh,true)
	@$(MAKE) -s --no-print-directory -f $(HERE)Makefile BUILD=$(BUILD) check-gui

# the graphical window (gui/): optional, so its checks need PyGObject with GTK 4 (skipped, with a message, when it is
# missing); ruff and mypy --strict run when installed. Part of `make check`.
check-gui:
	@if python3 -c 'import gi; gi.require_version("Gtk","4.0")' 2>/dev/null; then \
	    for t in $(HERE)gui/tests/test_*.py; do nice python3 -I $$t || exit 1; done; \
	    if command -v ruff >/dev/null; then ruff check --no-cache --config $(HERE)gui/pyproject.toml $(HERE)gui || exit 1; \
	    else echo "tapebox: ruff is not installed, the graphical window's lint is skipped"; fi; \
	    if command -v mypy >/dev/null; then (cd $(HERE)gui && mypy --cache-dir /dev/null tapeboxgui) || exit 1; \
	    else echo "tapebox: mypy is not installed, the graphical window's type check is skipped"; fi; \
	else echo "tapebox: the graphical window's checks are skipped (PyGObject with GTK 4 is not installed)"; fi

# the graphical window: Python files only, installed as they are (tapebox-gui finds them beside itself)
GUI_FILES := $(patsubst $(HERE)gui/%,%,$(wildcard $(HERE)gui/tapeboxgui/*.py $(HERE)gui/tapeboxgui/themes/*.css))
APP_ID := io.github.comus3.Tapebox
ICON_SIZES := 16 32 48 64 128
MAN_PAGES := tapebox tapebox-ui $(if $(SCRIBE),tapebox-scribe) tapebox-gui tapebox-models
# where the licence goes; LICENSEDIR= : nowhere (Debian has its own file for it)
LICENSEDIR ?= $(PREFIX)/share/licenses/tapebox

# System install (packagers): make install PREFIX=/usr DESTDIR="$$pkgdir"
install: all
	install -D -m 755 -t $(DESTDIR)$(PREFIX)/bin $(PROGRAMS:%=$(BUILD)/%) $(HERE)scripts/tapebox-models $(HERE)scripts/tapebox-gui
	for f in $(GUI_FILES); do install -D -m 644 $(HERE)gui/$$f $(DESTDIR)$(PREFIX)/share/tapebox/gui/$$f || exit 1; done
	install -D -m 644 $(HERE)gui/$(APP_ID).desktop $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop
	for n in $(ICON_SIZES); do \
	    install -D -m 644 $(HERE)gui/icons/icon_$$n.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${n}x$$n/apps/$(APP_ID).png || exit 1; done
	install -D -m 644 $(HERE)gui/$(APP_ID).metainfo.xml $(DESTDIR)$(PREFIX)/share/metainfo/$(APP_ID).metainfo.xml
	install -D -m 644 -t $(DESTDIR)$(PREFIX)/share/man/man1 $(MAN_PAGES:%=$(HERE)docs/man/%.1)
	$(if $(LICENSEDIR),install -D -m 644 $(HERE)LICENSE $(DESTDIR)$(LICENSEDIR)/LICENSE)
	install -D -m 644 -t $(DESTDIR)$(PREFIX)/share/doc/tapebox $(HERE)README.md
	cp -r $(HERE)examples $(DESTDIR)$(PREFIX)/share/doc/tapebox/

# Everything in one directory of your choice (a home directory install): the programs, tapebox-gui and the
# window's files in DEST/gui (no desktop entry or icon: a home setup has its own).
install-flat: all
	install -D -m 755 -t $(DEST) $(PROGRAMS:%=$(BUILD)/%) $(HERE)scripts/tapebox-models $(HERE)scripts/tapebox-gui
	for f in $(GUI_FILES); do install -D -m 644 $(HERE)gui/$$f $(DEST)/gui/$$f || exit 1; done

clean:
	rm -rf $(BUILD)
