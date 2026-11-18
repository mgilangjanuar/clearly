#import <AppKit/AppKit.h>

@interface SettingsWindowController : NSWindowController
- (instancetype)initWithChange:(void (^)(void))onChange;
@end
