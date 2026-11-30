LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE    := AliveWorld
LOCAL_SRC_FILES := main.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH) $(LOCAL_PATH)/mod
LOCAL_CPPFLAGS  := -O2 -std=c++17 -fvisibility=hidden -Wno-invalid-offsetof
LOCAL_LDLIBS    := -llog
include $(BUILD_SHARED_LIBRARY)
