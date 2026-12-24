#import "HDR.h"
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <string.h>

// MonitorPanel is private and optional. Load it only for an explicit HDR
// operation, without a link-time dependency or a required startup symbol.
@protocol MIHDRPanel <NSObject>
- (int)displayID;
- (BOOL)hasHDRModes;
- (BOOL)preferHDRModes;
- (void)setPreferHDRModes:(BOOL)enabled;
@end

@protocol MIHDRManager <NSObject>
- (NSArray *)displays;
@end

static Class managerClass(void) {
    static dispatch_once_t once;
    static Class cls;
    dispatch_once(&once, ^{
        // Keep the framework loaded for the lifetime of its ObjC classes.
        if (dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel",
                   RTLD_LOCAL | RTLD_LAZY)) {
            cls = NSClassFromString(@"MPDisplayMgr");
        }
    });
    return cls;
}

// Reject changed signatures before sending a typed Objective-C message.
// BOOL is encoded as a signed char or a native bool depending on the ABI.
static BOOL available(id obj, SEL selector, const char *returns, BOOL takesBool) {
    if (![obj respondsToSelector:selector]) return NO;
    NSMethodSignature *signature = [obj methodSignatureForSelector:selector];
    if (!signature || signature.numberOfArguments != (takesBool ? 3 : 2)) return NO;
    if (!strchr(returns, signature.methodReturnType[0])) return NO;
    return !takesBool || strchr("cB", [signature getArgumentTypeAtIndex:2][0]) != NULL;
}

static BOOL external(CGDirectDisplayID displayID) {
    return displayID != kCGNullDirectDisplay && CGDisplayIsOnline(displayID)
        && !CGDisplayIsBuiltin(displayID);
}

// desired == -1 is a read. Get a fresh panel list on every operation:
// changing from mirroring to extension can invalidate the previous objects.
static int preference(CGDirectDisplayID displayID, int desired) {
    if (![NSThread isMainThread] || !external(displayID)) return -1;
    @autoreleasepool {
        @try {
            Class cls = managerClass();
            if (!cls || ![cls isSubclassOfClass:NSObject.class]) return -1;
            __attribute__((objc_precise_lifetime)) id<MIHDRManager> manager = [[cls alloc] init];
            if (!available(manager, @selector(displays), "@", NO)) return -1;
            NSArray *panels = [manager.displays copy];
            if (![panels isKindOfClass:NSArray.class]) return -1;
            id<MIHDRPanel> match = nil;
            for (id<MIHDRPanel> panel in panels) {
                if (!available(panel, @selector(displayID), "iI", NO)) return -1;
                if ((CGDirectDisplayID)[panel displayID] != displayID) continue;
                if (match) return -1;
                match = panel;
            }
            if (!match || !available(match, @selector(hasHDRModes), "cB", NO)
                       || !available(match, @selector(preferHDRModes), "cB", NO)
                       || ![match hasHDRModes]) return -1;
            int current = [match preferHDRModes] ? 1 : 0;
            if (desired < 0 || desired == current) return current;
            if (!available(match, @selector(setPreferHDRModes:), "v", YES)
                || !external(displayID) || (CGDirectDisplayID)[match displayID] != displayID) return -1;
            [match setPreferHDRModes:desired != 0];
            return desired;
        } @catch (NSException *exception) {
            // A display disappearing while the framework is queried is nonfatal.
            (void)exception;
            return -1;
        }
    }
}

int mi_hdr_read(uint32_t displayID) {
    return preference(displayID, -1);
}

int mi_hdr_write(uint32_t displayID, int enabled) {
    if (enabled != 0 && enabled != 1) return 0;
    return preference(displayID, enabled) == enabled;
}
