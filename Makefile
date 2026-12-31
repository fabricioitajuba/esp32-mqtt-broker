SHELL := /bin/bash

PROJECT_NAME := esp32_mqtt_broker_v1.0.0
VERSION      := 2.0.0
NOTES        := Broker MQTT ESP32 com Bridge HiveMQ e Painel Web

IDF_EXPORT   := $(HOME)/esp/esp-idf-v6.1/export.sh
PORT         ?= /dev/ttyUSB0

SERVER_FW_DIR := server/web/firmware
VERSIONS_DIR  := $(SERVER_FW_DIR)/versions
MERGED_BIN := $(CURDIR)/build/$(PROJECT_NAME)_merged.bin

define RUN_IDF
	@if ! command -v idf.py >/dev/null 2>&1; then \
		if [ ! -f "$(IDF_EXPORT)" ]; then \
			echo "ERRO: Arquivo export.sh não encontrado em: $(IDF_EXPORT)"; \
			exit 1; \
		fi; \
		source "$(IDF_EXPORT)" >/dev/null; \
	fi; \
	idf.py
endef

define RUN_ESPTOOL
	@if ! command -v esptool.py >/dev/null 2>&1; then \
		if [ ! -f "$(IDF_EXPORT)" ]; then \
			echo "ERRO: Arquivo export.sh não encontrado em: $(IDF_EXPORT)"; \
			exit 1; \
		fi; \
		source "$(IDF_EXPORT)" >/dev/null; \
	fi; \
	esptool.py
endef

.PHONY: all target menuconfig build publish-ota flash monitor flash-monitor clean fullclean clean-versions erase build_merged flash_merged

all: build

target:
	$(RUN_IDF) set-target esp32

menuconfig:
	$(RUN_IDF) menuconfig

build:
	$(RUN_IDF) build
	@$(MAKE) publish-ota

# Copia o binário e os arquivos base para o servidor Docker
publish-ota:
	@mkdir -p $(VERSIONS_DIR)
	@mkdir -p $(SERVER_FW_DIR)/base
	@cp build/$(PROJECT_NAME).bin $(VERSIONS_DIR)/$(PROJECT_NAME).bin
	@cp build/bootloader/bootloader.bin $(SERVER_FW_DIR)/base/bootloader.bin
	@cp build/partition_table/partition-table.bin $(SERVER_FW_DIR)/base/partition-table.bin
	@if [ -f build/ota_data_initial.bin ]; then cp build/ota_data_initial.bin $(SERVER_FW_DIR)/base/ota_data_initial.bin; fi
	@python3 -c 'import os, json; files = sorted([f for f in os.listdir("$(VERSIONS_DIR)") if f.endswith(".bin")]); json.dump(files, open("$(SERVER_FW_DIR)/files.json", "w"), indent=2)'
	@python3 -c 'import json; json.dump({"version": "$(VERSION)", "file": "versions/$(PROJECT_NAME).bin", "notes": "$(NOTES)"}, open("$(SERVER_FW_DIR)/version.json", "w"), indent=2)'
	@echo "======================================================="
	@echo "Binário e arquivos base publicados no servidor!"
	@echo "======================================================="

flash:
	$(RUN_IDF) -p $(PORT) flash

monitor:
	$(RUN_IDF) -p $(PORT) monitor

flash-monitor:
	$(RUN_IDF) -p $(PORT) flash monitor

clean:
	$(RUN_IDF) clean

fullclean:
	$(RUN_IDF) fullclean

# Remove todos os binários antigos (exceto a versão atual) e atualiza o files.json
clean-versions:
	@find $(VERSIONS_DIR) -name "*.bin" ! -name "$(PROJECT_NAME).bin" -delete
	@$(MAKE) publish-ota

# Apaga toda a flash do ESP32 (inclui NVS, partições e OTA)
erase:
	$(RUN_IDF) -p $(PORT) erase-flash

# Compila o projeto, publica OTA e gera um único .bin mesclado no endereço 0x0
build_merged: build
	$(RUN_IDF) merge-bin --format raw -o $(MERGED_BIN)
	@echo "======================================================="
	@echo "Firmware único gerado em: $(MERGED_BIN)"
	@echo "======================================================="

# Grava o firmware único mesclado no endereço 0x0
flash_merged:
	@if [ ! -f "$(MERGED_BIN)" ]; then \
		echo "ERRO: Arquivo $(MERGED_BIN) não encontrado. Rode 'make build_merged' primeiro."; \
		exit 1; \
	fi
	$(RUN_ESPTOOL) --chip esp32 -p $(PORT) write_flash 0x0 $(MERGED_BIN)