#import <AppKit/AppKit.h>

@interface EnrollWindowController : NSWindowController
- (instancetype)initWithSaved:(void (^)(NSString* name))onSaved;
- (void)resetForm;
@end
