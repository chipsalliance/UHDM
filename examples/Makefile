# The UHDM examples (README.md), built against an INSTALLED UHDM with
# pkg-config.  From the UHDM checkout:
#
#   make install PREFIX=$HOME/uhdm          # build and install UHDM
#   make -C examples PREFIX=$HOME/uhdm      # build the examples into out/
#   make -C examples PREFIX=$HOME/uhdm run  # run them on out/design.uhdm
#
# `run` needs no Surelog: build_in_memory writes out/design.uhdm and the other
# examples read it.  With surelog on the PATH, `make surelog` makes
# out/surelog/slpp_all/surelog.uhdm from data/design.sv, and `run-surelog`
# runs the examples on it.  `run-python` runs python/walk.py (README.md says
# how to build the Python module).

PREFIX ?= /usr/local
# Where UHDM.pc is (lib/ or lib64/ under the prefix, or a system location).
# PKGCONF sets it on each call: before GNU make 4.4, $(shell) does not see
# the variables a Makefile exports.
export PKG_CONFIG_PATH := $(PREFIX)/lib/pkgconfig:$(PREFIX)/lib64/pkgconfig:$(PKG_CONFIG_PATH)
PKGCONF := PKG_CONFIG_PATH="$(PKG_CONFIG_PATH)" pkg-config

CXX ?= c++
CXXFLAGS ?= -O2 -g -Wall
# -isystem: no warnings from the UHDM headers.
UHDM_CFLAGS = $(patsubst -I%,-isystem %,$(shell $(PKGCONF) --cflags UHDM))
# The rpath finds libuhdm.so at run time when UHDM is a shared install.
UHDM_LIBS = $(shell $(PKGCONF) --libs UHDM) -Wl,-rpath,$(shell $(PKGCONF) --variable=libdir UHDM)

SURELOG ?= surelog
PYTHON ?= python3
OUT := out
EXAMPLES := load_and_walk build_in_memory hierarchy_html listener connectivity
BINS := $(addprefix $(OUT)/,$(EXAMPLES))

all: $(BINS)

$(OUT)/%: %.cpp
	@pkg-config --exists UHDM || { echo "pkg-config does not find UHDM: install UHDM (make install PREFIX=...) and pass the same PREFIX="; exit 1; }
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 $(CXXFLAGS) $(UHDM_CFLAGS) $< -o $@ $(UHDM_LIBS) -pthread

# The examples on a design made in memory: no Surelog needed.
$(OUT)/design.uhdm: $(OUT)/build_in_memory
	$(OUT)/build_in_memory $@

run: $(BINS) $(OUT)/design.uhdm
	$(OUT)/load_and_walk $(OUT)/design.uhdm 'top.g_sync[0].u_sync' top.u_wide.clk
	$(OUT)/hierarchy_html $(OUT)/design.uhdm $(OUT)/design.html
	$(OUT)/listener $(OUT)/design.uhdm
	$(OUT)/connectivity $(OUT)/design.uhdm top.clk

# The sample design through Surelog (fully elaborated: -elabuhdm).
SURELOG_UHDM := $(OUT)/surelog/slpp_all/surelog.uhdm
surelog: $(SURELOG_UHDM)
$(SURELOG_UHDM): data/design.sv
	@command -v $(SURELOG) >/dev/null || { echo "surelog is not on the PATH: skipping the Surelog examples"; exit 1; }
	$(SURELOG) -parse -elabuhdm -nocache $< -o $(OUT)/surelog

run-surelog: $(BINS) $(SURELOG_UHDM)
	$(OUT)/load_and_walk $(SURELOG_UHDM) 'work@top.g_sync[1].u_sync' top.u_narrow.q
	$(OUT)/hierarchy_html $(SURELOG_UHDM) $(OUT)/surelog.html
	$(OUT)/listener $(SURELOG_UHDM)
	$(OUT)/connectivity $(SURELOG_UHDM) top.async_in

# UHDM_PYTHONPATH: the directory that holds the `uhdm` package (README.md).
run-python: $(OUT)/design.uhdm
	PYTHONPATH=$(UHDM_PYTHONPATH):$(PYTHONPATH) $(PYTHON) python/walk.py $(OUT)/design.uhdm 'top.g_sync[0].u_sync' top.u_wide.clk

clean:
	rm -rf $(OUT)

.PHONY: all run surelog run-surelog run-python clean
