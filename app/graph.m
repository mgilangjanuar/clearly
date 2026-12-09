#import "graph.h"

#define GRAPH_N 600
#define DB_MIN -70.0f

@implementation GraphView {
    graph_sample_t _h[GRAPH_N];
    int _w;
}

- (instancetype)initWithFrame:(NSRect)r {
    if ((self = [super initWithFrame:r])) {
        _title = @"";
        _subtitle = @"";
        _dotColor = NSColor.tertiaryLabelColor;
        _primaryDb = NAN;
        [self clear];
    }
    return self;
}

- (void)clear {
    for (int i = 0; i < GRAPH_N; i++) _h[i] = (graph_sample_t){DB_MIN, DB_MIN, 1, 0, 0, 0};
    _w = 0;
    self.needsDisplay = YES;
}

- (void)push:(graph_sample_t)s {
    _h[_w] = s;
    _w = (_w + 1) % GRAPH_N;
}

- (graph_sample_t)at:(int)i {
    return _h[(_w + i) % GRAPH_N];
}

static CGFloat db_y(float db, NSRect r) {
    if (db < DB_MIN) db = DB_MIN;
    if (db > 0) db = 0;
    return NSMinY(r) + (db - DB_MIN) / -DB_MIN * NSHeight(r);
}

- (void)drawText:(NSString*)s at:(NSPoint)p size:(CGFloat)size weight:(NSFontWeight)w color:(NSColor*)c {
    [s drawAtPoint:p withAttributes:@{NSFontAttributeName : [NSFont systemFontOfSize:size weight:w], NSForegroundColorAttributeName : c}];
}

- (void)drawStatusLine:(NSRect)r {
    NSFont* font = [NSFont systemFontOfSize:11];
    CGFloat right = 0;
    if (isfinite(self.primaryDb)) {
        NSString* level = [NSString stringWithFormat:@"Nearest voice %.0f dBFS", self.primaryDb];
        NSDictionary* a = @{NSFontAttributeName : font, NSForegroundColorAttributeName : NSColor.secondaryLabelColor};
        CGFloat lw = [level sizeWithAttributes:a].width;
        [level drawAtPoint:NSMakePoint(NSMaxX(r) - lw, NSMinY(r)) withAttributes:a];
        right = lw + 10;
    }
    NSMutableParagraphStyle* ps = [[NSMutableParagraphStyle alloc] init];
    ps.lineBreakMode = NSLineBreakByTruncatingMiddle;
    NSDictionary* a = @{NSFontAttributeName : font, NSForegroundColorAttributeName : NSColor.secondaryLabelColor, NSParagraphStyleAttributeName : ps};
    [self.subtitle drawInRect:NSMakeRect(NSMinX(r), NSMinY(r), NSWidth(r) - right, NSHeight(r)) withAttributes:a];
}

- (void)drawLevels:(NSRect)r {
    [[NSColor.labelColor colorWithAlphaComponent:0.05] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:r xRadius:5 yRadius:5] fill];
    CGFloat dx = NSWidth(r) / (GRAPH_N - 1);

    [[NSColor.systemGreenColor colorWithAlphaComponent:0.16] setFill];
    for (int i = 0; i < GRAPH_N; i++) {
        graph_sample_t s = [self at:i];
        if (s.active && s.open && self.gateEnabled) NSRectFillUsingOperation(NSMakeRect(NSMinX(r) + i * dx, NSMinY(r), dx + 0.5, NSHeight(r)), NSCompositingOperationSourceOver);
    }

    NSBezierPath* in = [NSBezierPath bezierPath];
    NSBezierPath* out = [NSBezierPath bezierPath];
    [in moveToPoint:NSMakePoint(NSMinX(r), NSMinY(r))];
    for (int i = 0; i < GRAPH_N; i++) {
        graph_sample_t s = [self at:i];
        CGFloat x = NSMinX(r) + i * dx;
        [in lineToPoint:NSMakePoint(x, db_y(s.in_db, r))];
        NSPoint po = NSMakePoint(x, db_y(s.out_db, r));
        if (i == 0) [out moveToPoint:po];
        else [out lineToPoint:po];
    }
    [in lineToPoint:NSMakePoint(NSMaxX(r), NSMinY(r))];
    [in closePath];
    [[NSColor.secondaryLabelColor colorWithAlphaComponent:0.28] setFill];
    [in fill];
    [NSColor.systemGreenColor setStroke];
    out.lineWidth = 1.5;
    out.lineJoinStyle = NSLineJoinStyleRound;
    [out stroke];
}

- (void)drawNear:(NSRect)r {
    [[NSColor.labelColor colorWithAlphaComponent:0.05] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:r xRadius:5 yRadius:5] fill];
    if (!self.nearCheck) {
        NSString* s = self.gateEnabled ? @"Background distance is 0: every voice passes" : @"Gate off: noise suppression only";
        NSDictionary* a = @{NSFontAttributeName : [NSFont systemFontOfSize:10], NSForegroundColorAttributeName : NSColor.tertiaryLabelColor};
        NSSize sz = [s sizeWithAttributes:a];
        [s drawAtPoint:NSMakePoint(NSMidX(r) - sz.width / 2, NSMidY(r) - sz.height / 2) withAttributes:a];
        return;
    }
    CGFloat mid = NSMidY(r);
    NSBezierPath* zero = [NSBezierPath bezierPath];
    [zero moveToPoint:NSMakePoint(NSMinX(r) + 4, mid)];
    [zero lineToPoint:NSMakePoint(NSMaxX(r) - 4, mid)];
    CGFloat dash[] = {2, 3};
    [zero setLineDash:dash count:2 phase:0];
    [NSColor.tertiaryLabelColor setStroke];
    [zero stroke];
    CGFloat dx = NSWidth(r) / (GRAPH_N - 1);
    CGFloat half = NSHeight(r) / 2 - 2;
    for (int i = 0; i < GRAPH_N; i++) {
        graph_sample_t s = [self at:i];
        if (!s.active || !s.voiced) continue;
        float m = s.near * 2.0f - 1.0f;
        if (m > 1) m = 1;
        if (m < -1) m = -1;
        CGFloat h = m * half;
        [(s.near >= 0.5f ? NSColor.systemGreenColor : NSColor.systemRedColor) setFill];
        NSRectFill(NSMakeRect(NSMinX(r) + i * dx, h > 0 ? mid : mid + h, dx + 0.5, fabs(h) < 1 ? 1 : fabs(h)));
    }
}

- (void)drawLegend:(NSPoint)p {
    struct { NSColor* c; NSString* s; } items[] = {
        {[NSColor.secondaryLabelColor colorWithAlphaComponent:0.5], @"Mic"},
        {NSColor.systemGreenColor, @"To meeting"},
        {NSColor.systemRedColor, @"Far voice"},
    };
    CGFloat x = p.x;
    NSDictionary* a = @{NSFontAttributeName : [NSFont systemFontOfSize:10], NSForegroundColorAttributeName : NSColor.secondaryLabelColor};
    for (int i = 0; i < 3; i++) {
        if (i == 2 && !self.nearCheck) break;
        [items[i].c setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x, p.y + 3.5, 7, 7)] fill];
        [items[i].s drawAtPoint:NSMakePoint(x + 10, p.y) withAttributes:a];
        x += 14 + [items[i].s sizeWithAttributes:a].width + 10;
    }
    NSString* t = @"last 30 s";
    [t drawAtPoint:NSMakePoint(NSMaxX(self.bounds) - 14 - [t sizeWithAttributes:a].width, p.y) withAttributes:@{
        NSFontAttributeName : [NSFont systemFontOfSize:10],
        NSForegroundColorAttributeName : NSColor.tertiaryLabelColor
    }];
}

- (void)drawRect:(NSRect)dirty {
    NSRect b = self.bounds;
    CGFloat pad = 14, w = NSWidth(b) - 2 * pad;
    CGFloat top = NSMaxY(b);

    [self.dotColor setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(pad, top - 22, 9, 9)] fill];
    [self drawText:self.title at:NSMakePoint(pad + 15, top - 27) size:13 weight:NSFontWeightSemibold color:NSColor.labelColor];
    [self drawStatusLine:NSMakeRect(pad, top - 45, w, 15)];

    NSRect levels = NSMakeRect(pad, 62, w, top - 54 - 62);
    NSRect near = NSMakeRect(pad, 22, w, 34);
    [self drawLevels:levels];
    [self drawNear:near];
    [self drawLegend:NSMakePoint(pad, 4)];
}

@end
