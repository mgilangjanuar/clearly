#import <AppKit/AppKit.h>

typedef struct {
    float in_db, out_db, near;
    unsigned char open, voiced, active;
} graph_sample_t;

// Live view shown at the top of the menu: status, levels, gate and near/far voice over the last 30 s.
@interface GraphView : NSView
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* subtitle;
@property(nonatomic, strong) NSColor* dotColor;
@property(nonatomic) BOOL nearCheck;
// Speaking level of the nearest voice in dBFS, NAN while unknown.
@property(nonatomic) float primaryDb;
@property(nonatomic) BOOL gateEnabled;
- (void)push:(graph_sample_t)s;
- (void)clear;
@end
