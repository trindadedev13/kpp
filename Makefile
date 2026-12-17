
BUILD_DIR := .build
CMAKE := cmake

DEBUG ?= 0
ASAN ?= 0
INSTALL ?= 0
PREFIX ?=

KPP_STATIC ?= ON
KPP_SHARED ?= ON

CMAKE_ARGS := -S . -B $(BUILD_DIR)

ifeq ($(DEBUG),1)
    CMAKE_ARGS += -DCMAKE_BUILD_TYPE=Debug
else
    CMAKE_ARGS += -DCMAKE_BUILD_TYPE=Release
endif

ifeq ($(ASAN),1)
    CMAKE_ARGS += -DCMAKE_C_FLAGS=-fsanitize=address,undefined
    CMAKE_ARGS += -DCMAKE_CXX_FLAGS=-fsanitize=address,undefined
endif

CMAKE_ARGS += -DKPP_STATIC=$(KPP_STATIC)
CMAKE_ARGS += -DKPP_SHARED=$(KPP_SHARED)

# Android / Termux installation prefix
ifneq ($(PREFIX),)
    CMAKE_ARGS += -DCMAKE_INSTALL_PREFIX=$(PREFIX)
else ifneq ($(wildcard /system/build.prop),)
    CMAKE_ARGS += -DCMAKE_INSTALL_PREFIX=$(if $(HOME),$(HOME),./)
endif

.PHONY: all configure build clean rebuild install tests help

all: build

configure: $(BUILD_DIR)/CMakeCache.txt

$(BUILD_DIR)/CMakeCache.txt:
	$(CMAKE) $(CMAKE_ARGS)

build: configure
	cp $(BUILD_DIR)/compile_commands.json .
	$(CMAKE) --build $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR)

rebuild:
	$(MAKE) clean
	$(MAKE) all

install: all
	$(CMAKE) --install $(BUILD_DIR)

tests: all
ifeq ($(INSTALL),1)
	$(MAKE) install
	kpp examples/hello_world
else
	$(BUILD_DIR)/kpp examples/hello_world
endif

help:
	@echo "KPP build system"
	@echo ""
	@echo "Targets:"
	@echo "  all       Build KPP"
	@echo "  clean     Remove build directory"
	@echo "  rebuild   Clean and rebuild"
	@echo "  install   Build and install KPP"
	@echo "  tests     Build and run tests"
	@echo ""
	@echo "Options:"
	@echo "  DEBUG=1          Debug build"
	@echo "  ASAN=1           Address/Undefined Sanitizer"
	@echo "  INSTALL=1        Install before running tests"
	@echo "  PREFIX=path      Installation prefix"
	@echo "  KPP_STATIC=ON    Build static library"
	@echo "  KPP_SHARED=ON    Build shared library"
