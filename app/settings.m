#import "settings.h"

#import "prefs.h"

@implementation SettingsWindowController {
    void (^_onChange)(void);
    NSMutableArray<NSSlider*>* _sliders;
    NSMutableArray<NSTextField*>* _values;
    NSButton* _extract;
}

- (instancetype)initWithChange:(void (^)(void))onChange {
    NSWindow* w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 520, 10)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                backing:NSBackingStoreBuffered
                                                  defer:YES];
    w.title = @"Clearly Settings";
    w.releasedWhenClosed = NO;
    if ((self = [super initWithWindow:w])) {
        _onChange = [onChange copy];
        [self build];
        [w center];
    }
    return self;
}

- (void)build {
    _sliders = [NSMutableArray array];
    _values = [NSMutableArray array];
    NSMutableArray* rows = [NSMutableArray array];
    for (int i = 0; i < prefs_tuning_count(); i++) {
        const tuning_t* t = prefs_tuning(i);
        NSTextField* label = [NSTextField labelWithString:t->label];
        label.alignment = NSTextAlignmentRight;
        NSSlider* s = [NSSlider sliderWithValue:[NSUserDefaults.standardUserDefaults floatForKey:t->key]
                                       minValue:t->min
                                       maxValue:t->max
                                         target:self
                                         action:@selector(slid:)];
        s.tag = i;
        s.toolTip = t->help;
        [s.widthAnchor constraintEqualToConstant:260].active = YES;
        NSTextField* v = [NSTextField labelWithString:@""];
        v.font = [NSFont monospacedDigitSystemFontOfSize:NSFont.systemFontSize weight:NSFontWeightRegular];
        [v.widthAnchor constraintEqualToConstant:70].active = YES;
        [_sliders addObject:s];
        [_values addObject:v];
        [rows addObject:@[ label, s, v ]];
        NSTextField* help = [NSTextField wrappingLabelWithString:t->help];
        help.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
        help.textColor = NSColor.secondaryLabelColor;
        [help.widthAnchor constraintEqualToConstant:330].active = YES;
        [rows addObject:@[ NSGridCell.emptyContentView, help, NSGridCell.emptyContentView ]];
    }
    NSGridView* grid = [NSGridView gridViewWithViews:rows];
    grid.rowSpacing = 4;
    grid.columnSpacing = 10;
    for (int i = 0; i < prefs_tuning_count(); i++) {
        [grid mergeCellsInHorizontalRange:NSMakeRange(1, 2) verticalRange:NSMakeRange((NSUInteger)(2 * i + 1), 1)];
        [grid rowAtIndex:(NSInteger)(2 * i + 1)].bottomPadding = 8;
        [grid rowAtIndex:(NSInteger)(2 * i)].rowAlignment = NSGridRowAlignmentLastBaseline;
    }

    _extract = [NSButton checkboxWithTitle:@"Voice extraction: remove other voices that overlap yours"
                                    target:self
                                    action:@selector(toggledExtract:)];
    _extract.toolTip = @"A small neural network keeps only the allowed voices inside your speech.";
    NSButton* reset = [NSButton buttonWithTitle:@"Restore Defaults" target:self action:@selector(reset:)];
    NSStackView* stack = [NSStackView stackViewWithViews:@[ _extract, grid, reset ]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeTrailing;
    stack.spacing = 12;
    stack.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    self.window.contentView = stack;
    [self refreshValues];
}

- (void)refreshValues {
    for (int i = 0; i < prefs_tuning_count(); i++) {
        const tuning_t* t = prefs_tuning(i);
        float v = [NSUserDefaults.standardUserDefaults floatForKey:t->key];
        _sliders[i].floatValue = v;
        _values[i].stringValue = [NSString stringWithFormat:t->format, v];
    }
    _extract.state = [NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract] ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)toggledExtract:(NSButton*)b {
    [NSUserDefaults.standardUserDefaults setBool:b.state == NSControlStateValueOn forKey:kPrefExtract];
    [self changed];
}

- (void)slid:(NSSlider*)s {
    const tuning_t* t = prefs_tuning((int)s.tag);
    float v = s.floatValue;
    float step = (t->max - t->min) > 20 ? 1.0f : 0.1f;
    if (t->max - t->min < 1) step = 0.01f;
    v = roundf(v / step) * step;
    [NSUserDefaults.standardUserDefaults setFloat:v forKey:t->key];
    _values[s.tag].stringValue = [NSString stringWithFormat:t->format, v];
    [self changed];
}

- (void)reset:(id)sender {
    for (int i = 0; i < prefs_tuning_count(); i++) [NSUserDefaults.standardUserDefaults removeObjectForKey:prefs_tuning(i)->key];
    [NSUserDefaults.standardUserDefaults removeObjectForKey:kPrefExtract];
    [self refreshValues];
    [self changed];
}

- (void)changed {
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(fire) object:nil];
    [self performSelector:@selector(fire) withObject:nil afterDelay:0.4];
}

- (void)fire {
    if (_onChange) _onChange();
}

@end
