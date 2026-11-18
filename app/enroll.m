#import "enroll.h"

#import <AVFoundation/AVFoundation.h>

#include <unistd.h>

#import "core.h"

#define ENROLL_SECONDS 60.0
#define MIN_SPEECH 8.0

static NSString* quality(float eer);

static NSString* passage_text(int recording) {
    NSString* p = [[NSString stringWithUTF8String:enroll_passage(recording)] stringByReplacingOccurrencesOfString:@"\n  " withString:@" "];
    return [p stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

typedef NS_ENUM(NSInteger, EnrollState) { EnrollIdle, EnrollRecording, EnrollTraining };

@implementation EnrollWindowController {
    void (^_onSaved)(NSString*);
    NSTextField* _name;
    NSTextField* _source;
    NSLevelIndicator* _level;
    NSProgressIndicator* _speech;
    NSTextField* _status;
    NSButton* _primary;
    NSButton* _cancel;
    NSTimer* _timer;
    EnrollState _state;
    engine_t* _eng;
    processor_t* _proc;
    collector_t _col;
    BOOL _hasCol;
    NSDate* _started;
    NSString* _device;
    NSTextField* _passage;
    BOOL _add;
}

- (instancetype)initWithSaved:(void (^)(NSString*))onSaved {
    NSWindow* w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 540, 10)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                backing:NSBackingStoreBuffered
                                                  defer:YES];
    w.title = @"Enroll a Voice";
    w.releasedWhenClosed = NO;
    if ((self = [super initWithWindow:w])) {
        _onSaved = [onSaved copy];
        [self build];
        [w center];
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(closing:) name:NSWindowWillCloseNotification object:w];
    }
    return self;
}

- (void)build {
    NSTextField* nameLabel = [NSTextField labelWithString:@"Name"];
    _name = [NSTextField textFieldWithString:@""];
    _name.placeholderString = @"me";
    [_name.widthAnchor constraintEqualToConstant:200].active = YES;
    NSStackView* nameRow = [NSStackView stackViewWithViews:@[ nameLabel, _name ]];

    NSTextField* hint = [NSTextField wrappingLabelWithString:
        @"Use the mic, room and distance you use in meetings. Press Start, then read this aloud at your normal "
         "meeting volume. Keep talking naturally if you finish early."];
    hint.textColor = NSColor.secondaryLabelColor;

    NSString* passage = passage_text(0);
    NSTextField* text = [NSTextField wrappingLabelWithString:passage];
    _passage = text;
    text.font = [NSFont systemFontOfSize:15];
    text.selectable = NO;

    _source = [NSTextField labelWithString:@""];
    _source.textColor = NSColor.secondaryLabelColor;
    _level = [[NSLevelIndicator alloc] init];
    _level.levelIndicatorStyle = NSLevelIndicatorStyleContinuousCapacity;
    _level.minValue = 0;
    _level.maxValue = 60;
    _level.warningValue = 50;
    _level.criticalValue = 57;
    _speech = [[NSProgressIndicator alloc] init];
    _speech.indeterminate = NO;
    _speech.minValue = 0;
    _speech.maxValue = 25;
    NSGridView* meters = [NSGridView gridViewWithViews:@[
        @[ [NSTextField labelWithString:@"Level"], _level ],
        @[ [NSTextField labelWithString:@"Clear speech"], _speech ],
    ]];
    [meters columnAtIndex:1].width = 380;
    meters.rowSpacing = 8;

    _status = [NSTextField wrappingLabelWithString:@""];
    _cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel:)];
    _cancel.keyEquivalent = @"\033";
    _primary = [NSButton buttonWithTitle:@"Start" target:self action:@selector(primary:)];
    _primary.keyEquivalent = @"\r";
    NSStackView* buttons = [[NSStackView alloc] init];
    [buttons addView:_cancel inGravity:NSStackViewGravityTrailing];
    [buttons addView:_primary inGravity:NSStackViewGravityTrailing];

    NSStackView* stack = [NSStackView stackViewWithViews:@[ nameRow, hint, text, _source, meters, _status, buttons ]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 12;
    stack.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    [stack setCustomSpacing:4 afterView:_source];
    [text.widthAnchor constraintEqualToConstant:500].active = YES;
    [hint.widthAnchor constraintEqualToConstant:500].active = YES;
    [_status.widthAnchor constraintEqualToConstant:500].active = YES;
    [buttons.widthAnchor constraintEqualToConstant:500].active = YES;
    self.window.contentView = stack;
    [self resetForm];
}

- (void)resetForm {
    if (_state != EnrollIdle) return;
    speakers_t s;
    load_speakers(&s, NULL, 0);
    _name.stringValue = s.n == 0 ? @"me" : @"";
    free_speakers(&s);
    _name.enabled = YES;
    _level.doubleValue = 0;
    _speech.doubleValue = 0;
    _status.stringValue = @"";
    _status.textColor = NSColor.labelColor;
    _primary.title = @"Start";
    _primary.enabled = YES;
    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID in = resolve_input(NULL, &cfg, err, sizeof(err));
    dev_info_t info;
    if (in != kAudioObjectUnknown) devices_info(in, &info);
    _source.stringValue = in != kAudioObjectUnknown ? [@"Recording from " stringByAppendingString:[NSString stringWithUTF8String:info.name] ?: @""]
                                                    : [NSString stringWithUTF8String:err];
}

- (void)fail:(NSString*)msg {
    _status.stringValue = msg;
    _status.textColor = NSColor.systemRedColor;
}

- (void)primary:(id)sender {
    if (_state == EnrollIdle) [self start];
    else if (_state == EnrollRecording) [self finish];
}

- (void)cancel:(id)sender {
    if (_state == EnrollRecording) [self stopRecording];
    if (_state == EnrollTraining) return;
    [self.window close];
}

- (void)closing:(NSNotification*)n {
    if (_state == EnrollRecording) [self stopRecording];
}

- (void)start {
    NSString* name = [_name.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    if (!name.length) name = @"me";
    if (!valid_name(name.UTF8String)) {
        [self fail:@"Use 1 to 31 letters, digits, - or _ for the name."];
        return;
    }
    char path[1400];
    voice_path(name.UTF8String, path, sizeof(path));
    int recs = voice_recordings(name.UTF8String);
    _add = NO;
    if (access(path, F_OK) == 0) {
        NSAlert* a = [[NSAlert alloc] init];
        a.messageText = [NSString stringWithFormat:@"\"%@\" already exists", name];
        a.informativeText = recs ? [NSString stringWithFormat:@"Add this recording to its %d earlier one%@ (each with a different text) "
                                                               "for a stronger profile, or start over.", recs, recs == 1 ? @"" : @"s"]
                                 : @"Its earlier recording wasn't kept, so adding starts a new set of recordings.";
        [a addButtonWithTitle:@"Add Recording"];
        [a addButtonWithTitle:@"Start Over"];
        [a addButtonWithTitle:@"Cancel"];
        NSModalResponse r = [a runModal];
        if (r == NSAlertThirdButtonReturn) return;
        _add = r == NSAlertFirstButtonReturn;
    }
    _passage.stringValue = passage_text(_add ? recs : 0);
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] != AVAuthorizationStatusAuthorized) {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (granted) [self start];
                else [self fail:@"Clearly has no microphone access. Allow it in System Settings > Privacy & Security > Microphone."];
            });
        }];
        return;
    }

    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID in = resolve_input(NULL, &cfg, err, sizeof(err));
    if (in == kAudioObjectUnknown) {
        [self fail:[NSString stringWithUTF8String:err]];
        return;
    }
    dev_info_t info;
    devices_info(in, &info);
    _device = [NSString stringWithUTF8String:info.name];
    _proc = enroll_processor_create();
    collector_init(&_col, ENROLL_SECONDS + 2);
    _hasCol = YES;
    processor_set_frame_cb(_proc, collect_frame, &_col);
    engine_cfg_t ec = {.in_dev = in, .channel = cfg.channel >= 1 ? cfg.channel - 1 : -1, .proc = _proc};
    _eng = engine_start(&ec, err, sizeof(err));
    if (!_eng) {
        [self releaseCapture];
        [self fail:[NSString stringWithUTF8String:err]];
        return;
    }
    _state = EnrollRecording;
    _started = [NSDate date];
    _name.stringValue = name;
    _name.enabled = NO;
    _primary.title = @"Finish Early";
    _primary.enabled = NO;
    _status.textColor = NSColor.labelColor;
    _timer = [NSTimer timerWithTimeInterval:0.1 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
    [self tick];
}

- (void)tick {
    double left = ENROLL_SECONDS + _started.timeIntervalSinceNow;
    double speech = collector_speech_seconds(&_col);
    float lvl = atomic_load(&processor_stats(_proc)->in_db) + 60.0f;
    _level.doubleValue = lvl < 0 ? 0 : lvl;
    _speech.doubleValue = speech;
    _primary.enabled = speech >= MIN_SPEECH;
    _status.stringValue = [NSString stringWithFormat:@"%.0f s left, %.1f s of clear speech captured (aim for 25 s)", left > 0 ? left : 0, speech];
    if (left <= 0) [self finish];
}

- (void)stopRecording {
    [_timer invalidate];
    _timer = nil;
    engine_stop(_eng);
    _eng = NULL;
    [self releaseCapture];
    _state = EnrollIdle;
    [self resetForm];
}

- (void)releaseCapture {
    if (_eng) engine_stop(_eng);
    _eng = NULL;
    if (_proc) processor_destroy(_proc);
    _proc = NULL;
    if (_hasCol) collector_free(&_col);
    _hasCol = NO;
}

- (void)finish {
    [_timer invalidate];
    _timer = nil;
    engine_stop(_eng);
    _eng = NULL;
    _state = EnrollTraining;
    _primary.enabled = NO;
    _cancel.enabled = NO;
    _level.doubleValue = 0;
    _status.stringValue = @"Training the voice model…";
    NSString* name = _name.stringValue;
    NSString* device = _device;
    __block collector_t col = _col;
    int add = _add;
    _hasCol = NO;
    processor_destroy(_proc);
    _proc = NULL;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        voice_report_t rep;
        char path[1400], err[256] = "";
        int recs = 0;
        int rc = enroll_train_save(&col, name.UTF8String, device.UTF8String, add, &rep, &recs, path, sizeof(path), err,
                                   sizeof(err));
        collector_free(&col);
        NSString* error = [NSString stringWithUTF8String:err];
        dispatch_async(dispatch_get_main_queue(), ^{
            self->_state = EnrollIdle;
            self->_cancel.enabled = YES;
            [self resetForm];
            if (rc != 0) {
                [self fail:[NSString stringWithFormat:@"Could not train \"%@\": %@", name, error]];
                return;
            }
            self->_status.stringValue = [NSString stringWithFormat:@"Saved \"%@\" from %d recording%@: %.1f s of speech, separation error %.1f%% (%@). "
                                                                    "Enroll the same name again to add another text.",
                                                                   name, recs, recs == 1 ? @"" : @"s", rep.speech_seconds, rep.eer * 100,
                                                                   quality(rep.eer)];
            self->_status.textColor = rep.eer > 0.15f ? NSColor.systemOrangeColor : NSColor.labelColor;
            if (self->_onSaved) self->_onSaved(name);
        });
    });
}

static NSString* quality(float eer) {
    if (eer < 0.05f) return @"excellent";
    if (eer < 0.10f) return @"good";
    if (eer < 0.15f) return @"fair, expect a few dropped syllables";
    return @"weak; re-enroll closer to the mic, in a quieter room, for longer";
}

@end
