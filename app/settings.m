#import "settings.h"

#import "prefs.h"
#include "../dsp/extract.h"

static const CGFloat kWidth = 520;
static const CGFloat kInset = 24;
static const CGFloat kLabelWidth = 150;
static const CGFloat kValueWidth = 64;

typedef struct {
    NSString* title;
    int items[3];
    int n;
} section_t;

static const section_t kSections[] = {
    {@"Background voices", {0}, 1},
    {@"Noise", {1, 2, 5}, 3},
    {@"Timing", {3, 4}, 2},
    {@"Output", {6}, 1},
};

static NSTextField* label(NSString* s, CGFloat size, NSFontWeight weight, NSColor* color) {
    NSTextField* t = [NSTextField labelWithString:s];
    t.font = [NSFont systemFontOfSize:size weight:weight];
    t.textColor = color;
    return t;
}

static NSTextField* wrapping(NSString* s, CGFloat width) {
    NSTextField* t = [NSTextField wrappingLabelWithString:s];
    t.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    t.textColor = NSColor.secondaryLabelColor;
    t.preferredMaxLayoutWidth = width;
    [t.widthAnchor constraintEqualToConstant:width].active = YES;
    return t;
}

static NSBox* separator(void) {
    NSBox* b = [[NSBox alloc] init];
    b.boxType = NSBoxSeparator;
    [b.widthAnchor constraintEqualToConstant:kWidth - 2 * kInset].active = YES;
    return b;
}

@implementation SettingsWindowController {
    void (^_onChange)(void);
    NSMutableArray<NSSlider*>* _sliders;
    NSMutableArray<NSTextField*>* _values;
    NSSegmentedControl* _presets;
    NSTextField* _presetHelp;
    NSButton* _extract;
    NSButton* _disclosure;
    NSStackView* _advanced;
    NSStackView* _root;
}

- (instancetype)initWithChange:(void (^)(void))onChange {
    NSWindow* w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, kWidth, 10)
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

- (NSView*)environmentSection {
    NSMutableArray* labels = [NSMutableArray array];
    for (int i = 0; i < prefs_preset_count(); i++) [labels addObject:prefs_preset(i)->name];
    _presets = [NSSegmentedControl segmentedControlWithLabels:labels
                                                 trackingMode:NSSegmentSwitchTrackingSelectOne
                                                       target:self
                                                       action:@selector(pickedPreset:)];
    _presets.segmentDistribution = NSSegmentDistributionFillEqually;
    [_presets.widthAnchor constraintEqualToConstant:kWidth - 2 * kInset].active = YES;
    _presetHelp = wrapping(@"", kWidth - 2 * kInset);
    NSStackView* s = [NSStackView stackViewWithViews:@[
        label(@"Where are you?", NSFont.systemFontSize, NSFontWeightSemibold, NSColor.labelColor), _presets, _presetHelp
    ]];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = 8;
    return s;
}

- (NSView*)extractionSection {
    _extract = [NSButton checkboxWithTitle:@"Lower far voices that talk over the nearest voice"
                                    target:self
                                    action:@selector(toggledExtract:)];
    NSTextField* help = wrapping(@"A small neural network keeps the voice nearest the mic while it speaks. "
                                 @"It lowers an overlapping voice but does not remove it fully. Turn it off if "
                                 @"quiet speech from the nearest voice gets cut.",
                                 kWidth - 2 * kInset - 20);
    NSStackView* indented = [NSStackView stackViewWithViews:@[ help ]];
    indented.edgeInsets = NSEdgeInsetsMake(0, 20, 0, 0);
    NSStackView* s = [NSStackView stackViewWithViews:@[ _extract, indented ]];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = 4;
    return s;
}

- (NSView*)sliderSection:(const section_t*)sec {
    NSMutableArray* rows = [NSMutableArray array];
    CGFloat sliderWidth = kWidth - 2 * kInset - kLabelWidth - kValueWidth - 2 * 12;
    for (int j = 0; j < sec->n; j++) {
        int i = sec->items[j];
        const tuning_t* t = prefs_tuning(i);
        NSTextField* name = label(t->label, NSFont.systemFontSize, NSFontWeightRegular, NSColor.labelColor);
        NSSlider* s = [NSSlider sliderWithValue:0 minValue:t->min maxValue:t->max target:self action:@selector(slid:)];
        s.tag = i;
        s.toolTip = t->help;
        [s.widthAnchor constraintEqualToConstant:sliderWidth].active = YES;
        NSTextField* v = [NSTextField labelWithString:@""];
        v.font = [NSFont monospacedDigitSystemFontOfSize:NSFont.systemFontSize weight:NSFontWeightRegular];
        v.alignment = NSTextAlignmentRight;
        [v.widthAnchor constraintEqualToConstant:kValueWidth].active = YES;
        _sliders[i] = s;
        _values[i] = v;
        [rows addObject:@[ name, s, v ]];
        [rows addObject:@[ NSGridCell.emptyContentView, wrapping(t->help, sliderWidth + 12 + kValueWidth),
                           NSGridCell.emptyContentView ]];
    }
    NSGridView* grid = [NSGridView gridViewWithViews:rows];
    grid.rowSpacing = 4;
    grid.columnSpacing = 12;
    [grid columnAtIndex:0].width = kLabelWidth;
    for (int j = 0; j < sec->n; j++) {
        [grid mergeCellsInHorizontalRange:NSMakeRange(1, 2) verticalRange:NSMakeRange((NSUInteger)(2 * j + 1), 1)];
        [grid rowAtIndex:(NSInteger)(2 * j)].yPlacement = NSGridCellPlacementCenter;
        if (j + 1 < sec->n) [grid rowAtIndex:(NSInteger)(2 * j + 1)].bottomPadding = 12;
    }
    NSTextField* title = label(sec->title.uppercaseString, NSFont.smallSystemFontSize, NSFontWeightSemibold,
                               NSColor.secondaryLabelColor);
    NSStackView* s = [NSStackView stackViewWithViews:@[ title, grid ]];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = 10;
    return s;
}

- (void)build {
    int n = prefs_tuning_count();
    _sliders = [NSMutableArray arrayWithCapacity:(NSUInteger)n];
    _values = [NSMutableArray arrayWithCapacity:(NSUInteger)n];
    for (int i = 0; i < n; i++) {
        [_sliders addObject:(NSSlider*)[NSNull null]];
        [_values addObject:(NSTextField*)[NSNull null]];
    }

    _disclosure = [NSButton buttonWithTitle:@"" target:self action:@selector(toggledAdvanced:)];
    _disclosure.bezelStyle = NSBezelStyleDisclosure;
    [_disclosure setButtonType:NSButtonTypePushOnPushOff];
    NSButton* disclosureLabel = [NSButton buttonWithTitle:@"Advanced settings"
                                                   target:self
                                                   action:@selector(clickedAdvancedLabel:)];
    disclosureLabel.bordered = NO;
    NSStackView* disclosureRow = [NSStackView stackViewWithViews:@[ _disclosure, disclosureLabel ]];
    disclosureRow.spacing = 2;

    NSMutableArray* sections = [NSMutableArray array];
    for (size_t i = 0; i < sizeof(kSections) / sizeof(kSections[0]); i++)
        [sections addObject:[self sliderSection:&kSections[i]]];
    _advanced = [NSStackView stackViewWithViews:sections];
    _advanced.orientation = NSUserInterfaceLayoutOrientationVertical;
    _advanced.alignment = NSLayoutAttributeLeading;
    _advanced.spacing = 20;
    _advanced.edgeInsets = NSEdgeInsetsMake(4, 0, 0, 0);

    NSButton* reset = [NSButton buttonWithTitle:@"Restore Defaults" target:self action:@selector(reset:)];
    NSStackView* footer = [NSStackView stackViewWithViews:@[]];
    [footer addView:reset inGravity:NSStackViewGravityTrailing];
    [footer.widthAnchor constraintEqualToConstant:kWidth - 2 * kInset].active = YES;

    NSView* extraction = [self extractionSection];
    extraction.hidden = !EXTRACT_TRAINED;
    _root = [NSStackView stackViewWithViews:@[
        [self environmentSection], separator(), extraction, separator(), disclosureRow, _advanced, footer
    ]];
    _root.orientation = NSUserInterfaceLayoutOrientationVertical;
    _root.alignment = NSLayoutAttributeLeading;
    _root.spacing = 16;
    _root.edgeInsets = NSEdgeInsetsMake(20, kInset, kInset, kInset);
    [_root setCustomSpacing:12 afterView:disclosureRow];
    [_root setCustomSpacing:24 afterView:_advanced];
    [_root.widthAnchor constraintEqualToConstant:kWidth].active = YES;
    self.window.contentView = _root;

    BOOL open = [NSUserDefaults.standardUserDefaults boolForKey:kPrefAdvanced];
    _disclosure.state = open ? NSControlStateValueOn : NSControlStateValueOff;
    _advanced.hidden = !open;
    [self refreshValues];
    [self fit];
}

- (void)fit {
    [_root layoutSubtreeIfNeeded];
    NSRect f = self.window.frame;
    NSRect content = [self.window contentRectForFrameRect:f];
    content.size = _root.fittingSize;
    NSRect nf = [self.window frameRectForContentRect:content];
    nf.origin.x = f.origin.x;
    nf.origin.y = NSMaxY(f) - nf.size.height;
    [self.window setFrame:nf display:YES animate:self.window.isVisible];
}

- (void)refreshValues {
    for (int i = 0; i < prefs_tuning_count(); i++) {
        const tuning_t* t = prefs_tuning(i);
        float v = [NSUserDefaults.standardUserDefaults floatForKey:t->key];
        _sliders[i].floatValue = v;
        _values[i].stringValue = [NSString stringWithFormat:t->format, v];
    }
    BOOL ext = [NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract];
    _extract.state = ext ? NSControlStateValueOn : NSControlStateValueOff;
    int p = prefs_current_preset();
    if (p >= 0) {
        _presets.selectedSegment = p;
        _presetHelp.stringValue = prefs_preset(p)->help;
    } else {
        for (NSInteger s = 0; s < _presets.segmentCount; s++) [_presets setSelected:NO forSegment:s];
        _presetHelp.stringValue = @"Custom: you changed the advanced settings. Pick a place to start again from its values.";
    }
}

- (void)pickedPreset:(NSSegmentedControl*)c {
    prefs_apply_preset((int)c.selectedSegment);
    [self refreshValues];
    [self changed];
}

- (void)toggledExtract:(NSButton*)b {
    [NSUserDefaults.standardUserDefaults setBool:b.state == NSControlStateValueOn forKey:kPrefExtract];
    [self changed];
}

- (void)toggledAdvanced:(NSButton*)b {
    BOOL open = b.state == NSControlStateValueOn;
    [NSUserDefaults.standardUserDefaults setBool:open forKey:kPrefAdvanced];
    _advanced.hidden = !open;
    [self fit];
}

- (void)clickedAdvancedLabel:(id)sender {
    _disclosure.state = _disclosure.state == NSControlStateValueOn ? NSControlStateValueOff : NSControlStateValueOn;
    [self toggledAdvanced:_disclosure];
}

- (void)slid:(NSSlider*)s {
    const tuning_t* t = prefs_tuning((int)s.tag);
    float v = s.floatValue;
    v = roundf(v / t->step) * t->step;
    [NSUserDefaults.standardUserDefaults setFloat:v forKey:t->key];
    [self refreshValues];
    [self changed];
}

- (void)reset:(id)sender {
    prefs_apply_preset(0);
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
