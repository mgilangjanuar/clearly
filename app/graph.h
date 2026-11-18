#import <AppKit/AppKit.h>

typedef struct {
    float in_db, out_db, match;
    unsigned char open, voiced, active;
} graph_sample_t;

// Live view shown at the top of the menu: status, levels, gate and voice match over the last 30 s.
@interface GraphView : NSView
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* subtitle;
@property(nonatomic, strong) NSColor* dotColor;
@property(nonatomic) BOOL speakerCheck;
@property(nonatomic) BOOL gateEnabled;
- (void)push:(graph_sample_t)s;
- (void)clear;
@end
