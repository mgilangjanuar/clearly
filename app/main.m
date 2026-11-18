// Clearly menu bar app: runs the same engine as `clearly run` in-process, plus mic, voice and tuning controls.
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <unistd.h>

#import "core.h"
#import "enroll.h"
#import "graph.h"
#import "prefs.h"
#import "settings.h"

#define TICK_HZ 20.0
#define RETRY_SECONDS 2.0
#define HAL_DIR "/Library/Audio/Plug-Ins/HAL"

typedef NS_ENUM(NSInteger, RunState) {
    RunOff,
    RunOn,
    RunNoDriver,
    RunNoPermission,
    RunAskingPermission,
    RunError,
};

@interface Controller : NSObject <NSMenuDelegate>
@end

@implementation Controller {
    NSStatusItem* _item;
    NSMenu* _menu;
    GraphView* _graph;
    NSTimer* _timer;
    BOOL _menuOpen;
    BOOL _lastOpen;
    RunState _state;
    NSString* _error;
    NSString* _inputName;
    NSDate* _lastTry;
    engine_t* _eng;
    processor_t* _proc;
    speakers_t _spk;
    BOOL _spkLoaded;
    AudioObjectID _inDev;
    AudioObjectID _feedDev;
    EnrollWindowController* _enroll;
    SettingsWindowController* _settings;
    NSTask* _web;
    NSString* _webURL;
}

- (instancetype)init {
    if ((self = [super init])) {
        prefs_register();
        _item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
        _item.button.toolTip = @"Clearly";
        _menu = [[NSMenu alloc] init];
        _menu.delegate = self;
        _menu.autoenablesItems = NO;
        _item.menu = _menu;
        _graph = [[GraphView alloc] initWithFrame:NSMakeRect(0, 0, 340, 190)];
        [self watchDevices];
        _timer = [NSTimer timerWithTimeInterval:1.0 / TICK_HZ target:self selector:@selector(tick) userInfo:nil repeats:YES];
        [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
        [self startEngine];
    }
    return self;
}

#pragma mark Engine

- (BOOL)wantRunning {
    return [NSUserDefaults.standardUserDefaults boolForKey:kPrefRunning];
}

- (void)stopEngine {
    if (_eng) engine_stop(_eng);
    _eng = NULL;
    if (_proc) processor_destroy(_proc);
    _proc = NULL;
    if (_spkLoaded) free_speakers(&_spk);
    _spkLoaded = NO;
    _inDev = _feedDev = kAudioObjectUnknown;
}

- (void)startEngine {
    [self stopEngine];
    _lastTry = [NSDate date];
    _error = nil;
    if (![self wantRunning]) {
        [self setState:RunOff];
        return;
    }
    AVAuthorizationStatus auth = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (auth == AVAuthorizationStatusNotDetermined) {
        [self setState:RunAskingPermission];
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self startEngine]; });
        }];
        return;
    }
    if (auth != AVAuthorizationStatusAuthorized) {
        [self setState:RunNoPermission];
        return;
    }
    AudioObjectID feed = devices_by_uid(CLEARLY_FEED_UID);
    if (feed == kAudioObjectUnknown) {
        [self setState:RunNoDriver];
        return;
    }
    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID in = resolve_input(NULL, &cfg, err, sizeof(err));
    if (in == kAudioObjectUnknown) {
        _error = [NSString stringWithUTF8String:err];
        [self setState:RunError];
        return;
    }
    load_speakers(&_spk, NULL, 0);
    _spkLoaded = YES;
    proc_params_t pp = prefs_params();
    _proc = processor_create(&pp, &_spk);
    engine_cfg_t ec = {.in_dev = in, .channel = cfg.channel >= 1 ? cfg.channel - 1 : -1, .out_dev = feed, .proc = _proc};
    _eng = engine_start(&ec, err, sizeof(err));
    if (!_eng) {
        [self stopEngine];
        _error = [NSString stringWithUTF8String:err];
        [self setState:RunError];
        return;
    }
    dev_info_t info;
    devices_info(in, &info);
    _inputName = [NSString stringWithUTF8String:info.name];
    _inDev = in;
    _feedDev = feed;
    _graph.gateEnabled = pp.gate;
    _graph.speakerCheck = pp.gate && pp.speaker_gate && speakers_any_allowed(&_spk);
    [self setState:RunOn];
}

- (void)setState:(RunState)s {
    _state = s;
    _lastOpen = NO;
    [self refreshStatus];
}

- (void)watchDevices {
    AudioObjectPropertyAddress addrs[] = {
        {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
        {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    };
    __weak Controller* weak = self;
    for (int i = 0; i < 2; i++)
        AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &addrs[i], dispatch_get_main_queue(),
                                            ^(UInt32 n, const AudioObjectPropertyAddress* a) { [weak devicesChanged]; });
}

- (void)devicesChanged {
    if (![self wantRunning]) return;
    if (_state == RunAskingPermission || _state == RunNoPermission) return;
    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID feed = devices_by_uid(CLEARLY_FEED_UID);
    AudioObjectID in = resolve_input(NULL, &cfg, err, sizeof(err));
    if (!_eng || feed != _feedDev || in != _inDev) [self startEngine];
    else if (_menuOpen) [self rebuildMenu];
}

- (void)tick {
    graph_sample_t s = {-100, -100, 0, 0, 0, 0};
    if (_eng) {
        if (atomic_load(&engine_stats(_eng)->device_changed)) {
            [self startEngine];
            return;
        }
        proc_stats_t* st = processor_stats(_proc);
        s = (graph_sample_t){atomic_load(&st->in_db), atomic_load(&st->out_db), atomic_load(&st->speaker),
                             (unsigned char)atomic_load(&st->gate_open), (unsigned char)atomic_load(&st->voiced), 1};
        if (s.open != _lastOpen) {
            _lastOpen = s.open;
            [self refreshStatus];
        }
    } else if ([self wantRunning] && (_state == RunNoDriver || _state == RunError) && -_lastTry.timeIntervalSinceNow > RETRY_SECONDS) {
        [self startEngine];
    }
    [_graph push:s];
    if (_menuOpen) _graph.needsDisplay = YES;
}

#pragma mark Status

- (void)refreshStatus {
    NSString* symbol = @"waveform";
    NSString* title, *sub;
    NSColor* dot = NSColor.tertiaryLabelColor;
    BOOL gate = _graph.gateEnabled;
    switch (_state) {
        case RunOff:
            symbol = @"mic.slash";
            title = @"Clearly is off";
            sub = @"Clearly Microphone is silent";
            break;
        case RunNoDriver:
            symbol = @"exclamationmark.triangle";
            title = @"Driver not installed";
            sub = @"Choose Install Driver below";
            dot = NSColor.systemOrangeColor;
            break;
        case RunNoPermission:
            symbol = @"exclamationmark.triangle";
            title = @"No microphone access";
            sub = @"Allow Clearly in Privacy & Security > Microphone";
            dot = NSColor.systemOrangeColor;
            break;
        case RunAskingPermission:
            title = @"Waiting for microphone access";
            sub = @"Answer the macOS prompt";
            break;
        case RunError:
            symbol = @"exclamationmark.triangle";
            title = @"Can't start";
            sub = _error ?: @"";
            dot = NSColor.systemOrangeColor;
            break;
        case RunOn:
            sub = [NSString stringWithFormat:@"%@ → %@", _inputName, @CLEARLY_MIC_NAME];
            if (!gate) {
                title = @"Removing background noise";
                dot = NSColor.systemGreenColor;
            } else if (_lastOpen) {
                symbol = @"waveform.circle.fill";
                title = _graph.speakerCheck ? @"Passing your voice" : @"Passing voice";
                dot = NSColor.systemGreenColor;
            } else {
                title = @"Listening, muted";
                dot = NSColor.secondaryLabelColor;
            }
            break;
    }
    NSImage* img = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:@"Clearly"];
    img.template = YES;
    _item.button.image = img;
    _graph.title = title;
    _graph.subtitle = sub;
    _graph.dotColor = dot;
    if (_menuOpen) _graph.needsDisplay = YES;
}

#pragma mark Menu

- (void)menuNeedsUpdate:(NSMenu*)menu {
    if (menu == _menu) [self rebuildMenu];
}

- (void)menuWillOpen:(NSMenu*)menu {
    if (menu == _menu) {
        _menuOpen = YES;
        _graph.needsDisplay = YES;
    }
}

- (void)menuDidClose:(NSMenu*)menu {
    if (menu == _menu) _menuOpen = NO;
}

static NSString* U(const char* s) { return [NSString stringWithUTF8String:s] ?: @""; }

static NSMenuItem* item(NSString* title, SEL action, id target) {
    NSMenuItem* i = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:@""];
    i.target = target;
    return i;
}

static NSMenuItem* header(NSString* title) {
    if (@available(macOS 14.0, *)) return [NSMenuItem sectionHeaderWithTitle:title];
    NSMenuItem* i = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    i.enabled = NO;
    return i;
}

- (void)rebuildMenu {
    [_menu removeAllItems];
    NSMenuItem* g = [[NSMenuItem alloc] init];
    g.view = _graph;
    [_menu addItem:g];
    [_menu addItem:NSMenuItem.separatorItem];

    BOOL on = [self wantRunning];
    NSMenuItem* power = item(on ? @"Turn Clearly Off" : @"Turn Clearly On", @selector(togglePower:), self);
    power.keyEquivalent = @"t";
    [_menu addItem:power];
    if (_state == RunNoDriver) [_menu addItem:item(@"Install Driver…", @selector(installDriver:), self)];
    if (_state == RunNoPermission) [_menu addItem:item(@"Open Microphone Privacy Settings…", @selector(openPrivacy:), self)];
    [_menu addItem:NSMenuItem.separatorItem];

    NSMenuItem* mic = item(@"Microphone", nil, nil);
    mic.submenu = [self microphoneMenu];
    [_menu addItem:mic];
    NSMenuItem* voices = item(@"Voices", nil, nil);
    voices.submenu = [self voicesMenu];
    [_menu addItem:voices];
    NSMenuItem* settings = item(@"Settings…", @selector(openSettings:), self);
    settings.keyEquivalent = @",";
    [_menu addItem:settings];
    [_menu addItem:NSMenuItem.separatorItem];

    NSMenuItem* tools = item(@"Tools", nil, nil);
    NSMenu* tm = [[NSMenu alloc] init];
    [tm addItem:item(@"Open Web Tester…", @selector(openWeb:), self)];
    [tm addItem:item(@"Clean Up an Audio File…", @selector(processFile:), self)];
    [tm addItem:item(@"Score a Recording Against Voices…", @selector(scoreFile:), self)];
    [tm addItem:NSMenuItem.separatorItem];
    [tm addItem:item(@"Show Clearly Folder", @selector(openFolder:), self)];
    [tm addItem:item(_state == RunNoDriver ? @"Install Driver…" : @"Reinstall Driver…", @selector(installDriver:), self)];
    tools.submenu = tm;
    [_menu addItem:tools];

    NSMenuItem* login = item(@"Open at Login", @selector(toggleLogin:), self);
    login.state = SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
    [_menu addItem:login];
    [_menu addItem:NSMenuItem.separatorItem];
    NSMenuItem* quit = item(@"Quit Clearly", @selector(quit:), self);
    quit.keyEquivalent = @"q";
    [_menu addItem:quit];
}

- (NSMenu*)microphoneMenu {
    NSMenu* m = [[NSMenu alloc] init];
    m.autoenablesItems = NO;
    config_t cfg;
    config_load(&cfg);
    dev_info_t list[128];
    int n = devices_list(list, 128);
    dev_info_t def;
    devices_info(devices_default_input(), &def);
    dev_info_t* selected = NULL;

    NSMenuItem* d = item([NSString stringWithFormat:@"System Default (%@)", def.is_clearly ? @"Clearly" : U(def.name)], @selector(pickInput:), self);
    d.representedObject = @"";
    d.state = cfg.input_uid[0] ? NSControlStateValueOff : NSControlStateValueOn;
    [m addItem:d];
    if (!cfg.input_uid[0] && !def.is_clearly) selected = &def;
    [m addItem:NSMenuItem.separatorItem];
    BOOL found = NO;
    for (int i = 0; i < n; i++) {
        if (list[i].in_ch == 0 || list[i].is_clearly) continue;
        NSMenuItem* it = item([NSString stringWithUTF8String:list[i].name], @selector(pickInput:), self);
        it.representedObject = [NSString stringWithUTF8String:list[i].uid];
        if (cfg.input_uid[0] && !strcmp(cfg.input_uid, list[i].uid)) {
            it.state = NSControlStateValueOn;
            selected = &list[i];
            found = YES;
        }
        [m addItem:it];
    }
    if (cfg.input_uid[0] && !found) {
        NSMenuItem* gone = item([NSString stringWithFormat:@"%@ (not connected)", U(cfg.input_name)], nil, nil);
        gone.state = NSControlStateValueOn;
        gone.enabled = NO;
        [m addItem:gone];
    }
    if (selected && selected->in_ch > 1) {
        [m addItem:NSMenuItem.separatorItem];
        [m addItem:header(@"Channel")];
        NSMenuItem* mix = item(@"All Channels Mixed", @selector(pickChannel:), self);
        mix.tag = 0;
        mix.state = cfg.channel < 1 ? NSControlStateValueOn : NSControlStateValueOff;
        [m addItem:mix];
        for (int c = 1; c <= selected->in_ch && c <= 32; c++) {
            NSMenuItem* it = item([NSString stringWithFormat:@"Channel %d", c], @selector(pickChannel:), self);
            it.tag = c;
            it.state = cfg.channel == c ? NSControlStateValueOn : NSControlStateValueOff;
            [m addItem:it];
        }
    }
    return m;
}

- (NSMenu*)voicesMenu {
    NSMenu* m = [[NSMenu alloc] init];
    m.autoenablesItems = NO;
    speakers_t s;
    load_speakers(&s, NULL, 0);
    if (s.n == 0) {
        NSMenuItem* none = item(@"No voices enrolled", nil, nil);
        none.enabled = NO;
        [m addItem:none];
    } else {
        [m addItem:header(@"Checked voices pass, others are blocked")];
        NSMenu* forget = [[NSMenu alloc] init];
        for (int i = 0; i < s.n; i++) {
            NSString* name = [NSString stringWithUTF8String:s.voices[i].name];
            NSMenuItem* it = item(name, @selector(toggleVoice:), self);
            it.representedObject = name;
            it.state = s.allowed[i] ? NSControlStateValueOn : NSControlStateValueOff;
            it.toolTip = [NSString stringWithFormat:@"%.0f s of speech, enrolled on %@", s.voices[i].speech_seconds, U(s.voices[i].device)];
            [m addItem:it];
            NSMenuItem* f = item(name, @selector(forgetVoice:), self);
            f.representedObject = name;
            [forget addItem:f];
        }
        [m addItem:NSMenuItem.separatorItem];
        NSMenuItem* fi = item(@"Delete Voice", nil, nil);
        fi.submenu = forget;
        [m addItem:fi];
    }
    free_speakers(&s);
    [m addItem:item(@"Enroll a Voice…", @selector(openEnroll:), self)];
    return m;
}

#pragma mark Actions

- (void)togglePower:(id)sender {
    [NSUserDefaults.standardUserDefaults setBool:![self wantRunning] forKey:kPrefRunning];
    [_graph clear];
    [self startEngine];
}

- (void)pickInput:(NSMenuItem*)sender {
    config_t cfg;
    config_load(&cfg);
    NSString* uid = sender.representedObject;
    if (!uid.length) {
        cfg.input_uid[0] = cfg.input_name[0] = 0;
    } else {
        AudioObjectID id = devices_by_uid(uid.UTF8String);
        dev_info_t info;
        devices_info(id, &info);
        snprintf(cfg.input_uid, sizeof(cfg.input_uid), "%s", info.uid);
        snprintf(cfg.input_name, sizeof(cfg.input_name), "%s", info.name);
        if (cfg.channel > info.in_ch) cfg.channel = 1;
    }
    config_save(&cfg);
    [self startEngine];
}

- (void)pickChannel:(NSMenuItem*)sender {
    config_t cfg;
    config_load(&cfg);
    cfg.channel = (int)sender.tag;
    config_save(&cfg);
    [self startEngine];
}

- (void)saveAllowed:(NSArray<NSString*>*)names {
    config_t cfg;
    config_load(&cfg);
    snprintf(cfg.allow, sizeof(cfg.allow), "%s", [names componentsJoinedByString:@","].UTF8String);
    config_save(&cfg);
}

- (void)toggleVoice:(NSMenuItem*)sender {
    speakers_t s;
    load_speakers(&s, NULL, 0);
    NSMutableArray* allowed = [NSMutableArray array];
    for (int i = 0; i < s.n; i++) {
        NSString* name = [NSString stringWithUTF8String:s.voices[i].name];
        BOOL on = s.allowed[i];
        if ([name isEqualToString:sender.representedObject]) on = !on;
        if (on) [allowed addObject:name];
    }
    free_speakers(&s);
    if (!allowed.count) {
        [self alert:@"At least one voice must stay allowed" info:@"Allow or enroll another voice before removing this one."];
        return;
    }
    [self saveAllowed:allowed];
    [self startEngine];
}

- (void)forgetVoice:(NSMenuItem*)sender {
    NSString* name = sender.representedObject;
    NSAlert* a = [[NSAlert alloc] init];
    a.messageText = [NSString stringWithFormat:@"Delete the voice \"%@\"?", name];
    a.informativeText = @"Its profile and recordings are removed. You can enroll it again later.";
    [a addButtonWithTitle:@"Delete"];
    [a addButtonWithTitle:@"Cancel"];
    a.buttons[0].hasDestructiveAction = YES;
    [NSApp activateIgnoringOtherApps:YES];
    if ([a runModal] != NSAlertFirstButtonReturn) return;
    voice_forget(name.UTF8String);
    config_t cfg;
    config_load(&cfg);
    if (cfg.allow[0]) {
        NSMutableArray* keep = [NSMutableArray array];
        for (NSString* n in [[NSString stringWithUTF8String:cfg.allow] componentsSeparatedByString:@","])
            if (n.length && [n caseInsensitiveCompare:name] != NSOrderedSame) [keep addObject:n];
        [self saveAllowed:keep];
    }
    [self startEngine];
}

- (void)openEnroll:(id)sender {
    __weak Controller* weak = self;
    if (!_enroll) _enroll = [[EnrollWindowController alloc] initWithSaved:^(NSString* name) { [weak startEngine]; }];
    else [_enroll resetForm];
    [self present:_enroll.window];
}

- (void)openSettings:(id)sender {
    __weak Controller* weak = self;
    if (!_settings) _settings = [[SettingsWindowController alloc] initWithChange:^{ [weak startEngine]; }];
    [self present:_settings.window];
}

- (void)present:(NSWindow*)w {
    [NSApp activateIgnoringOtherApps:YES];
    [w makeKeyAndOrderFront:nil];
}

- (void)openPrivacy:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone"]];
}

- (void)openFolder:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:config_dir()]]];
}

- (void)toggleLogin:(id)sender {
    SMAppService* svc = SMAppService.mainAppService;
    NSError* err = nil;
    BOOL ok = svc.status == SMAppServiceStatusEnabled ? [svc unregisterAndReturnError:&err] : [svc registerAndReturnError:&err];
    if (svc.status == SMAppServiceStatusRequiresApproval) [SMAppService openSystemSettingsLoginItems];
    else if (!ok) [self alert:@"Could not change Open at Login" info:err.localizedDescription ?: @""];
}

- (void)installDriver:(id)sender {
    NSString* src = [NSBundle.mainBundle pathForResource:@"ClearlyMic" ofType:@"driver"];
    if (!src) {
        [self alert:@"Driver not bundled" info:@"Rebuild the app with `make app`."];
        return;
    }
    NSString* q = [src stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"];
    NSString* sh = [NSString stringWithFormat:@"rm -rf " HAL_DIR "/ClearlyMic.driver && cp -R '%@' " HAL_DIR "/ && killall -9 coreaudiod", q];
    NSString* script = [NSString stringWithFormat:@"do shell script \"%@\" with administrator privileges",
                                                  [[sh stringByReplacingOccurrencesOfString:@"\\" withString:@"\\\\"]
                                                      stringByReplacingOccurrencesOfString:@"\"" withString:@"\\\""]];
    NSAlert* a = [[NSAlert alloc] init];
    a.messageText = @"Install the Clearly Microphone driver?";
    a.informativeText = @"This copies the driver to /Library/Audio/Plug-Ins/HAL and restarts Core Audio. Sound in every app drops for a second, so don't do it during a call.";
    [a addButtonWithTitle:@"Install"];
    [a addButtonWithTitle:@"Cancel"];
    [NSApp activateIgnoringOtherApps:YES];
    if ([a runModal] != NSAlertFirstButtonReturn) return;
    [self stopEngine];
    NSDictionary* err = nil;
    [[[NSAppleScript alloc] initWithSource:script] executeAndReturnError:&err];
    if (err && [err[NSAppleScriptErrorNumber] integerValue] != -128)
        [self alert:@"Driver install failed" info:err[NSAppleScriptErrorMessage] ?: @""];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [self startEngine]; });
}

#pragma mark Bundled CLI

- (NSString*)cliPath {
    return [NSBundle.mainBundle pathForResource:@"clearly" ofType:nil];
}

- (void)runCLI:(NSArray<NSString*>*)args done:(void (^)(int status, NSString* output))done {
    NSTask* t = [[NSTask alloc] init];
    t.executableURL = [NSURL fileURLWithPath:[self cliPath]];
    t.arguments = args;
    NSPipe* p = [NSPipe pipe];
    t.standardOutput = p;
    t.standardError = p;
    NSError* err = nil;
    if (![t launchAndReturnError:&err]) {
        done(-1, err.localizedDescription);
        return;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSData* d = [p.fileHandleForReading readDataToEndOfFile];
        [t waitUntilExit];
        NSString* out = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] ?: @"";
        dispatch_async(dispatch_get_main_queue(), ^{ done(t.terminationStatus, [out stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]); });
    });
}

- (void)openWeb:(id)sender {
    if (_web.running && _webURL) {
        [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:_webURL]];
        return;
    }
    _web = [[NSTask alloc] init];
    _web.executableURL = [NSURL fileURLWithPath:[self cliPath]];
    _web.arguments = @[ @"web" ];
    NSPipe* p = [NSPipe pipe];
    _web.standardOutput = p;
    _web.standardError = [NSFileHandle fileHandleWithNullDevice];
    __weak Controller* weak = self;
    p.fileHandleForReading.readabilityHandler = ^(NSFileHandle* h) {
        NSData* d = h.availableData;
        if (!d.length) {
            h.readabilityHandler = nil;
            return;
        }
        NSString* s = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding];
        NSRange r = [s rangeOfString:@"http://localhost:[0-9]+" options:NSRegularExpressionSearch];
        if (r.location != NSNotFound) {
            NSString* url = [s substringWithRange:r];
            dispatch_async(dispatch_get_main_queue(), ^{
                Controller* c = weak;
                if (c) c->_webURL = url;
            });
        }
    };
    NSError* err = nil;
    if (![_web launchAndReturnError:&err]) [self alert:@"Could not start the web tester" info:err.localizedDescription];
}

- (void)processFile:(id)sender {
    NSOpenPanel* open = [NSOpenPanel openPanel];
    open.allowedContentTypes = @[ UTTypeWAV ];
    open.message = @"Choose a WAV recording to clean up with the current settings";
    [NSApp activateIgnoringOtherApps:YES];
    if ([open runModal] != NSModalResponseOK) return;
    NSURL* in = open.URL;
    NSSavePanel* save = [NSSavePanel savePanel];
    save.allowedContentTypes = @[ UTTypeWAV ];
    save.directoryURL = in.URLByDeletingLastPathComponent;
    save.nameFieldStringValue = [in.lastPathComponent.stringByDeletingPathExtension stringByAppendingString:@"-clearly.wav"];
    if ([save runModal] != NSModalResponseOK) return;
    NSURL* out = save.URL;
    NSArray* args = [@[ @"process", in.path, out.path ] arrayByAddingObjectsFromArray:prefs_cli_args()];
    [self runCLI:args done:^(int status, NSString* output) {
        if (status == 0) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ out ]];
        else [self alert:@"Could not process the file" info:output];
    }];
}

- (void)scoreFile:(id)sender {
    NSOpenPanel* open = [NSOpenPanel openPanel];
    open.allowedContentTypes = @[ UTTypeWAV ];
    open.message = @"Choose a WAV recording to compare with the allowed voices";
    [NSApp activateIgnoringOtherApps:YES];
    if ([open runModal] != NSModalResponseOK) return;
    [self runCLI:@[ @"score", open.URL.path ] done:^(int status, NSString* output) {
        [self alert:status == 0 ? @"Voice match" : @"Could not score the file" info:output];
    }];
}

- (void)alert:(NSString*)msg info:(NSString*)info {
    NSAlert* a = [[NSAlert alloc] init];
    a.messageText = msg;
    a.informativeText = info;
    [NSApp activateIgnoringOtherApps:YES];
    [a runModal];
}

- (void)quit:(id)sender {
    [NSApp terminate:nil];
}

- (void)shutdown {
    [self stopEngine];
    if (_web.running) [_web terminate];
}

@end

@interface AppDelegate : NSObject <NSApplicationDelegate>
@property(strong) Controller* controller;
@end

@implementation AppDelegate
- (void)applicationDidFinishLaunching:(NSNotification*)n {
    self.controller = [[Controller alloc] init];
}
- (void)applicationWillTerminate:(NSNotification*)n {
    [self.controller shutdown];
}
@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* app = NSApplication.sharedApplication;
        AppDelegate* d = [[AppDelegate alloc] init];
        app.delegate = d;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        [app run];
    }
    return 0;
}
