TARGET := iphone:clang:latest:13.0

include $(THEOS)/makefiles/common.mk

APPLICATION_NAME = QuarkLink

ARCHS = arm64

QuarkLink_FILES = QuarkLinkApp.mm
QuarkLink_FRAMEWORKS = UIKit WebKit Foundation
QuarkLink_CFLAGS = -fobjc-arc

include $(THEOS_MAKE_PATH)/application.mk
