cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (Release recommended for retail PS1 RAM budget)" FORCE)
endif()

project(
	PSXGPT
	LANGUAGES    C CXX ASM
	VERSION      4.1.0
	DESCRIPTION  "PSXGPT 4.1 - Offline-First 6-Brain MoE LLM + Retro SPU Speech for PlayStation 1"
)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

# PSXGPT 4.1 Retail PlayStation 1 Executable (streams SHARED.EMB, BPE31.BIN, ROUTER.BIN & EXPERTS.PAK from CD)
psn00bsdk_add_executable(
	psxgpt_chat
	GPREL
	src/chat_main.c
	src/turn_engine.c
	src/ui_font.c
	src/bpe_v2.c
	src/infer.c
	src/psxq.c
	src/expert_loader.c
	src/l2_cache.c
	src/memcard.c
	src/router.c
	src/tools.c
	src/factbook.c
	src/net_search.c
	src/art.c
	src/sound.c
	src/speech.c
	src/sound_data.c
	src/logo_assets.c
)

target_compile_definitions(
	psxgpt_chat
	PRIVATE
		USE_CLUSTER_V31=1
		BPE_DYNAMIC_ONLY=1
		ROUTER_V2_ONLY=1
		INFER_INT8_EMB_ONLY=1
)

target_compile_options(
	psxgpt_chat
	PRIVATE
		-Wall
		-Wextra
		-fno-strict-aliasing
)

# Cold UI / tool / speech modules use -Os to keep retail PS1 stack headroom >= 48 KiB
# while hot LLM inference (infer.c, psxq.c) compiles at full speed.
set_source_files_properties(
	src/chat_main.c
	src/tools.c
	src/art.c
	src/memcard.c
	src/net_search.c
	src/factbook.c
	src/ui_font.c
	src/speech.c
	PROPERTIES COMPILE_OPTIONS "-Os"
)

target_link_options(
	psxgpt_chat
	PRIVATE
		-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/psxgpt_chat.map
)

# Optional CD-ROM disc image target: automatically enabled once the 11 prebuilt
# data files from the PSXGPT v4.1 release ZIP are extracted into assets/.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/SHARED.EMB")
	psn00bsdk_add_cd_image(
		psxgpt3
		psxgpt_chat
		iso_psxgpt3.xml
		DEPENDS psxgpt_chat system_chat.cnf
			assets/SHARED.EMB
			assets/BPE31.BIN
			assets/ROUTER.BIN
			assets/EXPERTS.IDX
			assets/EXPERTS.PAK
			assets/FACTBK.IDX
			assets/FACTBK.BIN
			assets/OBJECTS.BIN
			assets/MELODIES.BIN
			assets/SCIENCE.BIN
			assets/BGM.BIN
	)
else()
	message(STATUS "assets/SHARED.EMB not found: building PSXCHAT.EXE (psxgpt_chat) only. See docs/BUILDING.md to repack a full CD image.")
endif()
