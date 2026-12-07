LOCAL_PATH := $(call my-dir)

# ── ImGui ─────────────────────────────────────────────────────────────────────
include $(CLEAR_VARS)
LOCAL_MODULE    := imgui
LOCAL_SRC_FILES := imgui/imgui.cpp \
                   imgui/imgui_draw.cpp \
                   imgui/imgui_tables.cpp \
                   imgui/imgui_widgets.cpp \
                   imgui/backends/imgui_impl_opengl3.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)/imgui \
                    $(LOCAL_PATH)/imgui/backends
LOCAL_CPPFLAGS  := -std=c++17 -O2 -fPIC -DIMGUI_IMPL_OPENGL_ES3
LOCAL_LDLIBS    := -lGLESv3 -lEGL
include $(BUILD_STATIC_LIBRARY)

# ── Cheat ─────────────────────────────────────────────────────────────────────
include $(CLEAR_VARS)
LOCAL_MODULE        := cf_cheat
LOCAL_SRC_FILES     := cf_cheat.cpp
LOCAL_C_INCLUDES    := $(LOCAL_PATH)/imgui \
                       $(LOCAL_PATH)/imgui/backends
LOCAL_STATIC_LIBRARIES := imgui dobby
LOCAL_LDLIBS        := -llog -lGLESv3 -lEGL
LOCAL_CPPFLAGS      := -std=c++17 -O2 -fPIC -DIMGUI_IMPL_OPENGL_ES3
include $(BUILD_SHARED_LIBRARY)
