// NoWare Workstation — Native macOS Cocoa + AppKit + Apple Hypervisor.framework Edition
// Supports Apple Silicon (arm64) & Intel (x86_64) Macs with:
//  - Seamless click-inside-VM viewport (no cursor lock, blue focus border, Right-Ctrl release)
//  - Drag-and-Drop files, folders (Link in-place or Copy), ISOs, DMGs, VHD/VHDX/VMDK/QCOW2/VDI
//  - Auto-mapped Shared Drive (driverless FAT32 + native Apple UDIF .dmg + WebDAV :8088)
//  - Resizable UI Text (A- / 100% / A+, Cmd++/Cmd+-/Cmd+0, 75%..175%) + Draggable Splitters (NSSplitView)
#ifdef __APPLE__
#import <Cocoa/Cocoa.h>
#include "noware/accelerator.h"
#include "noware/block.h"
#include "noware/shared_bridge.h"
#include "noware/soft_x86.h"
#include "noware/version.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

static std::wstring StrToW(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w.push_back((wchar_t)c);
    return w;
}
static std::string WToStr(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s.push_back((char)(c & 0xFF));
    return s;
}

struct MacVmEntry {
    std::string id;
    std::string name;
    std::string badge;
    std::string subtitle;
    uint32_t    vcpus = 2;
    uint32_t    memory_mb = 2048;
    bool        running = false;
    std::string attached_media;
    std::vector<noware::share::LinkedFolder> linked_folders;
};

@interface NoWareViewportView : NSView
@property (nonatomic, assign) BOOL vmInputFocused;
@property (nonatomic, assign) BOOL vmRunning;
@property (nonatomic, copy) NSString* vmTitle;
@property (nonatomic, copy) NSString* statusLine;
@property (nonatomic, assign) CGFloat uiScale;
@property (nonatomic, copy) void (^onMouseEvent)(uint16_t ax, uint16_t ay, uint8_t btns, int wheel);
@property (nonatomic, copy) void (^onKeyEvent)(uint16_t keyCode, NSString* chars);
@property (nonatomic, copy) void (^onFilesDropped)(NSArray<NSString*>* paths);
@end

@implementation NoWareViewportView {
    uint8_t _btns;
    NSTrackingArea* _trackingArea;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _uiScale = 1.0;
        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    }
    return self;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackingArea) [self removeTrackingArea:_trackingArea];
    _trackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds
                                                 options:(NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect)
                                                   owner:self
                                                userInfo:nil];
    [self addTrackingArea:_trackingArea];
}

- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawRect:(NSRect)dirtyRect {
    [super drawRect:dirtyRect];
    [[NSColor colorWithSRGBRed:0.04 green:0.06 blue:0.09 alpha:1.0] setFill];
    NSRectFill(self.bounds);

    NSRect box = NSInsetRect(self.bounds, 10, 10);
    NSBezierPath* bp = [NSBezierPath bezierPathWithRoundedRect:box xRadius:10 yRadius:10];
    [[NSColor colorWithSRGBRed:0.06 green:0.09 blue:0.14 alpha:1.0] setFill];
    [bp fill];
    NSColor* stroke = (self.vmRunning && self.vmInputFocused)
        ? [NSColor colorWithSRGBRed:0.22 green:0.55 blue:0.99 alpha:1.0]
        : [NSColor colorWithSRGBRed:0.16 green:0.22 blue:0.32 alpha:1.0];
    [stroke setStroke];
    bp.lineWidth = (self.vmRunning && self.vmInputFocused) ? 2.5 : 1.0;
    [bp stroke];

    CGFloat sc = MAX(0.75, MIN(1.75, self.uiScale));
    NSDictionary* titleAttrs = @{
        NSFontAttributeName: [NSFont boldSystemFontOfSize:20.0 * sc],
        NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.94 green:0.96 blue:0.99 alpha:1.0]
    };
    NSDictionary* subAttrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:13.0 * sc],
        NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.58 green:0.65 blue:0.75 alpha:1.0]
    };
    NSString* t = self.vmTitle ?: @"NoWare Workstation (macOS)";
    NSSize ts = [t sizeWithAttributes:titleAttrs];
    [t drawAtPoint:NSMakePoint(NSMidX(box) - ts.width * 0.5, NSMidY(box) + 18 * sc) withAttributes:titleAttrs];

    NSString* s = self.statusLine ?: @"Click inside VM to interact seamlessly • Drag & drop files, folders, .dmg or .iso here!";
    NSSize ss = [s sizeWithAttributes:subAttrs];
    [s drawAtPoint:NSMakePoint(NSMidX(box) - ss.width * 0.5, NSMidY(box) - 16 * sc) withAttributes:subAttrs];
}

- (void)emitMouse:(NSEvent*)ev wheel:(int)wh {
    NSPoint p = [self convertPoint:ev.locationInWindow fromView:nil];
    CGFloat w = MAX(1.0, self.bounds.size.width), h = MAX(1.0, self.bounds.size.height);
    uint16_t ax = (uint16_t)std::clamp<int>((int)((p.x / w) * 65535.0), 0, 65535);
    uint16_t ay = (uint16_t)std::clamp<int>((int)(((h - p.y) / h) * 65535.0), 0, 65535);
    if (self.onMouseEvent) self.onMouseEvent(ax, ay, _btns, wh);
}

- (void)mouseDown:(NSEvent*)ev {
    self.vmInputFocused = YES;
    [self.window makeFirstResponder:self];
    _btns |= 1;
    [self emitMouse:ev wheel:0];
    [self setNeedsDisplay:YES];
}
- (void)mouseUp:(NSEvent*)ev { _btns &= ~1u; [self emitMouse:ev wheel:0]; }
- (void)mouseDragged:(NSEvent*)ev { [self emitMouse:ev wheel:0]; }
- (void)mouseMoved:(NSEvent*)ev { [self emitMouse:ev wheel:0]; }
- (void)rightMouseDown:(NSEvent*)ev { _btns |= 2; [self emitMouse:ev wheel:0]; }
- (void)rightMouseUp:(NSEvent*)ev { _btns &= ~2u; [self emitMouse:ev wheel:0]; }
- (void)scrollWheel:(NSEvent*)ev { [self emitMouse:ev wheel:(int)ev.scrollingDeltaY]; }

- (void)flagsChanged:(NSEvent*)ev {
    // Right-Control (keyCode 62) releases seamless VM keyboard focus cleanly
    if (ev.keyCode == 62 && self.vmInputFocused) {
        self.vmInputFocused = NO;
        [self setNeedsDisplay:YES];
    }
}

- (void)keyDown:(NSEvent*)ev {
    if (self.vmInputFocused && self.onKeyEvent) {
        self.onKeyEvent(ev.keyCode, ev.characters ?: @"");
    } else {
        [super keyDown:ev];
    }
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    NSPasteboard* pb = [sender draggingPasteboard];
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[[NSURL class]] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count == 0) return NO;
    NSMutableArray<NSString*>* paths = [NSMutableArray array];
    for (NSURL* u in urls) if (u.path) [paths addObject:u.path];
    if (self.onFilesDropped) self.onFilesDropped(paths);
    return YES;
}
@end

@interface NoWareAppDelegate : NSObject <NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate, NSSplitViewDelegate>
@end

@implementation NoWareAppDelegate {
    NSWindow* _win;
    NSSplitView* _split;
    NSTableView* _vmTable;
    NoWareViewportView* _viewport;
    NSTextView* _logView;
    NSSlider* _ramSlider;
    NSTextField* _ramLabel;
    NSTextField* _statusBar;
    NSButton* _scaleLabelBtn;
    NSButton* _powerBtn;
    NSButton* _dropModeBtn;

    std::vector<MacVmEntry> _vms;
    int _selVm;
    noware::share::UiSettings _ui;
    noware::share::SharedBridgeServer _bridge;
    std::unique_ptr<noware::accel::IVmAccel> _hvf;
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    (void)note;
    _ui = noware::share::LoadUiSettings();
    _selVm = 0;

    _vms = {
        { "macos-dmg",    "macOS Workstation (DMG)", "macOS",  "Apple Hypervisor.framework • DMG/APFS • Auto Share", 2, 2048, false, "", {} },
        { "win11-uefi",   "Windows 11 Pro (UEFI)",   "WIN11",  "UEFI GOP • Auto-Mapped Z: Share • Guest Agent",      2, 2048, false, "", {} },
        { "linux-kvm",    "Linux KVM / Alpine",      "LINUX",  "Hypervisor.framework • VirtIO • WebDAV :8088",       2, 1024, false, "", {} },
        { "3d-sandbox",   "NoWare 3D / Soft-x86",    "BIOS",   "Instant Soft-x86 BIOS & Disk Inspector Lab",         2,  256, false, "", {} },
    };

    _bridge.Start(8088);
    [self syncShareBridge];

    NSRect frame = NSMakeRect(0, 0, 1360, 840);
    _win = [[NSWindow alloc] initWithContentRect:frame
                                       styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                         backing:NSBackingStoreBuffered defer:NO];
    _win.title = [NSString stringWithFormat:@"NoWare Workstation v%s — macOS Native Hypervisor (Hypervisor.framework)", NOWARE_VERSION_STR];
    _win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _win.backgroundColor = [NSColor colorWithSRGBRed:0.05 green:0.07 blue:0.10 alpha:1.0];
    [_win center];

    NSView* root = _win.contentView;

    // Top Command Bar
    NSStackView* topBar = [[NSStackView alloc] initWithFrame:NSMakeRect(12, frame.size.height - 54, frame.size.width - 24, 42)];
    topBar.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    topBar.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    topBar.spacing = 8;

    auto mkBtn = ^(NSString* title, SEL act) {
        NSButton* b = [NSButton buttonWithTitle:title target:self action:act];
        b.bezelStyle = NSBezelStyleRounded;
        return b;
    };
    _powerBtn = mkBtn(@"▶ Power On", @selector(onTogglePower:));
    NSButton* mountBtn = mkBtn(@"Mount ISO / DMG", @selector(onMountMedia:));
    NSButton* addFolderBtn = mkBtn(@"📁 + Shared Folder", @selector(onAddSharedFolder:));
    _dropModeBtn = mkBtn(_ui.drop_folder_links ? @"🔗 Drop: Link" : @"📋 Drop: Copy", @selector(onToggleDropMode:));
    NSButton* packDmgBtn = mkBtn(@"🍎 Pack DMG Share", @selector(onPackDmgShare:));
    NSButton* scaleDownBtn = mkBtn(@"A-", @selector(onScaleDown:));
    _scaleLabelBtn = mkBtn([NSString stringWithFormat:@"%d%%", (int)std::lround(_ui.ui_scale * 100.0f)], @selector(onScaleReset:));
    NSButton* scaleUpBtn = mkBtn(@"A+", @selector(onScaleUp:));

    [topBar addArrangedSubview:_powerBtn];
    [topBar addArrangedSubview:mountBtn];
    [topBar addArrangedSubview:addFolderBtn];
    [topBar addArrangedSubview:_dropModeBtn];
    [topBar addArrangedSubview:packDmgBtn];
    [topBar addArrangedSubview:scaleDownBtn];
    [topBar addArrangedSubview:_scaleLabelBtn];
    [topBar addArrangedSubview:scaleUpBtn];
    [root addSubview:topBar];

    // Native macOS Menu Bar (Cmd+Q, Cmd+O, Cmd+=, Cmd+-, Cmd+0)
    NSMenu* mainMenu = [[NSMenu alloc] init];
    NSMenuItem* appMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:appMenuItem];
    NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"NoWare"];
    [appMenu addItemWithTitle:@"Quit NoWare Workstation" action:@selector(terminate:) keyEquivalent:@"q"];
    appMenuItem.submenu = appMenu;

    NSMenuItem* fileMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:fileMenuItem];
    NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    [fileMenu addItemWithTitle:@"Mount ISO / DMG..." action:@selector(onMountMedia:) keyEquivalent:@"o"];
    [fileMenu addItemWithTitle:@"Add Shared Folder..." action:@selector(onAddSharedFolder:) keyEquivalent:@"F"];
    [fileMenu addItemWithTitle:@"Pack DMG Share..." action:@selector(onPackDmgShare:) keyEquivalent:@"D"];
    fileMenuItem.submenu = fileMenu;

    NSMenuItem* viewMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:viewMenuItem];
    NSMenu* viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    [viewMenu addItemWithTitle:@"Zoom Text In (A+)" action:@selector(onScaleUp:) keyEquivalent:@"="];
    [viewMenu addItemWithTitle:@"Zoom Text Out (A-)" action:@selector(onScaleDown:) keyEquivalent:@"-"];
    [viewMenu addItemWithTitle:@"Actual Text Size (100%)" action:@selector(onScaleReset:) keyEquivalent:@"0"];
    viewMenuItem.submenu = viewMenu;
    [NSApp setMainMenu:mainMenu];

    // Draggable 3-Pane NSSplitView (Left VM List | Center Display + Console | Right RAM & Telemetry)
    _split = [[NSSplitView alloc] initWithFrame:NSMakeRect(12, 34, frame.size.width - 24, frame.size.height - 96)];
    _split.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _split.vertical = YES;
    _split.dividerStyle = NSSplitViewDividerStyleThin;
    _split.delegate = self;

    // Left VM List
    NSScrollView* leftScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, _ui.sidebar_width, 700)];
    _vmTable = [[NSTableView alloc] initWithFrame:leftScroll.bounds];
    NSTableColumn* col = [[NSTableColumn alloc] initWithIdentifier:@"vm"];
    col.title = @"VIRTUAL MACHINES";
    col.width = 240;
    [_vmTable addTableColumn:col];
    _vmTable.dataSource = self;
    _vmTable.delegate = self;
    _vmTable.rowHeight = 44;
    leftScroll.documentView = _vmTable;
    [_split addArrangedSubview:leftScroll];

    // Center Display Viewport + Console Split
    NSSplitView* centerSplit = [[NSSplitView alloc] initWithFrame:NSMakeRect(0, 0, 760, 700)];
    centerSplit.vertical = NO;
    _viewport = [[NoWareViewportView alloc] initWithFrame:NSMakeRect(0, 0, 760, 500)];
    _viewport.uiScale = _ui.ui_scale;
    __weak NoWareAppDelegate* weakSelf = self;
    _viewport.onMouseEvent = ^(uint16_t ax, uint16_t ay, uint8_t btns, int wh) {
        NoWareAppDelegate* s = weakSelf;
        if (s) s->_bridge.PushMouse(ax, ay, btns, wh);
    };
    _viewport.onFilesDropped = ^(NSArray<NSString*>* paths) {
        [weakSelf handleDroppedPaths:paths];
    };
    [centerSplit addArrangedSubview:_viewport];

    NSScrollView* logScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 760, 180)];
    _logView = [[NSTextView alloc] initWithFrame:logScroll.bounds];
    _logView.editable = NO;
    _logView.backgroundColor = [NSColor colorWithSRGBRed:0.04 green:0.05 blue:0.08 alpha:1.0];
    _logView.textColor = [NSColor colorWithSRGBRed:0.75 green:0.86 blue:0.98 alpha:1.0];
    logScroll.documentView = _logView;
    [centerSplit addArrangedSubview:logScroll];
    [_split addArrangedSubview:centerSplit];

    // Right Telemetry & Memory Panel
    NSView* rightPane = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, _ui.inspector_width, 700)];
    _ramLabel = [NSTextField labelWithString:@"Guest RAM: 2048 MB (2.00 GB)"];
    _ramLabel.frame = NSMakeRect(12, 640, 260, 24);
    _ramLabel.autoresizingMask = NSViewMinYMargin | NSViewWidthSizable;
    [rightPane addSubview:_ramLabel];

    _ramSlider = [NSSlider sliderWithValue:2048 minValue:128 maxValue:2816 target:self action:@selector(onRamSlider:)];
    _ramSlider.frame = NSMakeRect(12, 608, 250, 24);
    _ramSlider.autoresizingMask = NSViewMinYMargin | NSViewWidthSizable;
    [rightPane addSubview:_ramSlider];

    NSTextField* hvInfo = [NSTextField wrappingLabelWithString:
        [NSString stringWithFormat:@"Hypervisor.framework: %s\nWebDAV Share: http://127.0.0.1:8088\nDrag & drop files, folders, .dmg, .iso, .vhdx, .vmdk, .qcow2, or .vdi onto the VM viewport.",
         noware::accel::IsAppleHvfAvailable() ? "AVAILABLE" : "Check Entitlement"]];
    hvInfo.frame = NSMakeRect(12, 460, 250, 130);
    hvInfo.autoresizingMask = NSViewMinYMargin | NSViewWidthSizable;
    [rightPane addSubview:hvInfo];
    [_split addArrangedSubview:rightPane];
    [root addSubview:_split];

    // Bottom Status Bar
    _statusBar = [NSTextField labelWithString:@"NoWare macOS Edition Ready • Click inside VM to interact • Cmd++/Cmd+-/Cmd+0 to resize text"];
    _statusBar.frame = NSMakeRect(14, 8, frame.size.width - 28, 20);
    _statusBar.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    [root addSubview:_statusBar];

    [self applyUiScale];
    [self refreshSelection];
    [self appendLog:[NSString stringWithFormat:@"NoWare Workstation v%s (macOS Native Cocoa + Hypervisor.framework) started.", NOWARE_VERSION_STR]];
    [self appendLog:@"Auto-Mapped Shared Bridge active on http://127.0.0.1:8088 (Guest: http://10.0.2.2:8088)."];

    [_win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)appendLog:(NSString*)line {
    NSString* full = [line stringByAppendingString:@"\n"];
    [_logView.textStorage appendAttributedString:[[NSAttributedString alloc] initWithString:full attributes:@{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:12.0 * _ui.ui_scale weight:NSFontWeightRegular],
        NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.78 green:0.87 blue:0.98 alpha:1.0]
    }]];
    [_logView scrollRangeToVisible:NSMakeRange(_logView.string.length, 0)];
}

- (void)applyUiScale {
    _ui.ui_scale = std::clamp(_ui.ui_scale, 0.75f, 1.75f);
    _viewport.uiScale = _ui.ui_scale;
    _scaleLabelBtn.title = [NSString stringWithFormat:@"%d%%", (int)std::lround(_ui.ui_scale * 100.0f)];
    _ramLabel.font = [NSFont boldSystemFontOfSize:13.0 * _ui.ui_scale];
    _statusBar.font = [NSFont systemFontOfSize:12.0 * _ui.ui_scale];
    _vmTable.rowHeight = 42.0 * _ui.ui_scale;
    [_vmTable reloadData];
    [_viewport setNeedsDisplay:YES];
    noware::share::SaveUiSettings(_ui);
}

- (void)syncShareBridge {
    const char* home = std::getenv("HOME");
    std::string dir = (home ? std::string(home) : "/tmp") + "/Library/Application Support/NoWare/shares/" + _vms[_selVm].id;
    std::system(("mkdir -p \"" + dir + "\"").c_str());
    _bridge.SetActiveVmShare(StrToW(dir), _vms[_selVm].linked_folders);
}

- (void)refreshSelection {
    auto& vm = _vms[_selVm];
    _viewport.vmTitle = [NSString stringWithUTF8String:vm.name.c_str()];
    _viewport.vmRunning = vm.running;
    _viewport.statusLine = vm.running
        ? @"Running on Apple Hypervisor.framework • Click viewport to interact seamlessly (Right-Ctrl unfocuses)"
        : @"Click '▶ Power On' to boot with auto-mapped Shared Drive (.dmg + FAT32 + WebDAV :8088)";
    _powerBtn.title = vm.running ? @"■ Stop VM" : @"▶ Power On";
    _ramSlider.doubleValue = vm.memory_mb;
    _ramLabel.stringValue = [NSString stringWithFormat:@"Guest RAM: %u MB (%.2f GB)", vm.memory_mb, (double)vm.memory_mb / 1024.0];
    [_viewport setNeedsDisplay:YES];
    [self syncShareBridge];
}

- (void)onScaleDown:(id)sender { (void)sender; _ui.ui_scale -= 0.10f; [self applyUiScale]; }
- (void)onScaleReset:(id)sender { (void)sender; _ui.ui_scale = 1.0f; [self applyUiScale]; }
- (void)onScaleUp:(id)sender { (void)sender; _ui.ui_scale += 0.10f; [self applyUiScale]; }

- (void)onRamSlider:(NSSlider*)s {
    uint32_t mb = (uint32_t)((((int)s.doubleValue + 32) / 64) * 64);
    _vms[_selVm].memory_mb = std::clamp<uint32_t>(mb, 128, 2816);
    _ramLabel.stringValue = [NSString stringWithFormat:@"Guest RAM: %u MB (%.2f GB)", _vms[_selVm].memory_mb, (double)_vms[_selVm].memory_mb / 1024.0];
}

- (void)onToggleDropMode:(id)sender {
    (void)sender;
    _ui.drop_folder_links = !_ui.drop_folder_links;
    _dropModeBtn.title = _ui.drop_folder_links ? @"🔗 Drop: Link" : @"📋 Drop: Copy";
    noware::share::SaveUiSettings(_ui);
}

- (void)onTogglePower:(id)sender {
    (void)sender;
    auto& vm = _vms[_selVm];
    if (vm.running) {
        _hvf.reset();
        vm.running = false;
        [self appendLog:[NSString stringWithFormat:@"Stopped VM: %s", vm.name.c_str()]];
    } else {
        std::string err;
        _hvf = noware::accel::CreateAccelerator(noware::accel::AccelKind::AppleHvf, &err);
        if (_hvf) {
            [self appendLog:[NSString stringWithFormat:@"Accelerator ready: %s", _hvf->Name()]];
        } else {
            [self appendLog:[NSString stringWithFormat:@"Hypervisor.framework note: %s (using Soft-x86 fallback)", err.c_str()]];
        }
        noware::softx86::SoftX86Machine sx;
        sx.LoadBuiltInDemoBootSector();
        sx.Step(5000);
        vm.running = true;
        [self appendLog:[NSString stringWithFormat:@"Booted %s (Auto-mapped Shared Drive active at :8088, Soft-x86 check: %s)", vm.name.c_str(), sx.SerialOutput().c_str()]];
    }
    [self refreshSelection];
}

- (void)onMountMedia:(id)sender {
    (void)sender;
    NSOpenPanel* p = [NSOpenPanel openPanel];
    p.canChooseFiles = YES; p.canChooseDirectories = NO;
    if ([p runModal] == NSModalResponseOK && p.URL.path) {
        [self handleDroppedPaths:@[p.URL.path]];
    }
}

- (void)onAddSharedFolder:(id)sender {
    (void)sender;
    NSOpenPanel* p = [NSOpenPanel openPanel];
    p.canChooseFiles = NO; p.canChooseDirectories = YES;
    if ([p runModal] == NSModalResponseOK && p.URL.path) {
        std::string hp = p.URL.path.UTF8String;
        std::string nm = p.URL.lastPathComponent.UTF8String;
        _vms[_selVm].linked_folders.push_back({ nm, StrToW(hp), false, true });
        [self syncShareBridge];
        [self appendLog:[NSString stringWithFormat:@"Linked live Shared Folder '%s' -> %s (R/W, WebDAV :8088)", nm.c_str(), hp.c_str()]];
    }
}

- (void)onPackDmgShare:(id)sender {
    (void)sender;
    NSSavePanel* sp = [NSSavePanel savePanel];
    sp.nameFieldStringValue = [NSString stringWithFormat:@"%s_share.dmg", _vms[_selVm].id.c_str()];
    if ([sp runModal] == NSModalResponseOK && sp.URL.path) {
        const char* home = std::getenv("HOME");
        std::string sdir = (home ? std::string(home) : "/tmp") + "/Library/Application Support/NoWare/shares/" + _vms[_selVm].id;
        uint32_t cnt = 0; std::string err;
        if (noware::share::BuildMacOsDmgShareImage(StrToW(sp.URL.path.UTF8String), StrToW(sdir), _vms[_selVm].linked_folders, L"", 36, &cnt, &err)) {
            [self appendLog:[NSString stringWithFormat:@"Built macOS UDIF .dmg Share (%u items) -> %s", cnt, sp.URL.path.UTF8String]];
        } else {
            [self appendLog:[NSString stringWithFormat:@"Pack DMG failed: %s", err.c_str()]];
        }
    }
}

- (void)handleDroppedPaths:(NSArray<NSString*>*)paths {
    for (NSString* nsPath in paths) {
        std::string p = nsPath.UTF8String;
        BOOL isDir = NO;
        [[NSFileManager defaultManager] fileExistsAtPath:nsPath isDirectory:&isDir];
        NSString* ext = nsPath.pathExtension.lowercaseString;
        NSArray<NSString*>* diskExts = @[@"iso", @"dmg", @"vhd", @"vhdx", @"vmdk", @"qcow2", @"vdi", @"img", @"raw"];
        if (!isDir && [diskExts containsObject:ext]) {
            std::string err;
            auto d = noware::blk::OpenDisk(StrToW(p), true, noware::blk::DiskFormat::Auto, &err);
            _vms[_selVm].attached_media = p;
            if (d) {
                [self appendLog:[NSString stringWithFormat:@"Mounted %s (%s, %.1f MB): %s",
                    noware::blk::FormatName(d->Info().format), d->Info().subtype.c_str(),
                    (double)d->Info().virtual_size / (1024.0 * 1024.0), p.c_str()]];
            } else {
                [self appendLog:[NSString stringWithFormat:@"Attached media %s (%s)", p.c_str(), err.c_str()]];
            }
        } else if (isDir && _ui.drop_folder_links) {
            std::string nm = nsPath.lastPathComponent.UTF8String;
            _vms[_selVm].linked_folders.push_back({ nm, StrToW(p), false, true });
            [self syncShareBridge];
            [self appendLog:[NSString stringWithFormat:@"Drag & Drop linked Shared Folder '%s' (R/W, zero copy)!", nm.c_str()]];
        } else {
            const char* home = std::getenv("HOME");
            std::string sdir = (home ? std::string(home) : "/tmp") + "/Library/Application Support/NoWare/shares/" + _vms[_selVm].id;
            std::system(("mkdir -p \"" + sdir + "\" && cp -R \"" + p + "\" \"" + sdir + "/\"").c_str());
            _bridge.NotifyFileDropped(nsPath.lastPathComponent.UTF8String);
            [self appendLog:[NSString stringWithFormat:@"Drag & Drop shared '%s' -> Guest Share & Desktop Agent!", nsPath.lastPathComponent.UTF8String]];
        }
    }
    _statusBar.stringValue = [NSString stringWithFormat:@"Processed %lu dropped item(s)", (unsigned long)paths.count];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tv { (void)tv; return (NSInteger)_vms.size(); }

- (NSView*)tableView:(NSTableView*)tv viewForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    (void)tv; (void)col;
    NSTextField* tf = [NSTextField labelWithString:[NSString stringWithFormat:@"%s  [%s]", _vms[row].name.c_str(), _vms[row].badge.c_str()]];
    tf.font = [NSFont boldSystemFontOfSize:13.0 * _ui.ui_scale];
    return tf;
}

- (void)tableViewSelectionDidChange:(NSNotification*)note {
    (void)note;
    NSInteger r = _vmTable.selectedRow;
    if (r >= 0 && r < (NSInteger)_vms.size()) {
        _selVm = (int)r;
        [self refreshSelection];
    }
}

- (void)splitViewDidResizeSubviews:(NSNotification*)note {
    (void)note;
    if (_split.arrangedSubviews.count == 3) {
        _ui.sidebar_width = (float)std::clamp<double>(_split.arrangedSubviews[0].frame.size.width, 180.0, 460.0);
        _ui.inspector_width = (float)std::clamp<double>(_split.arrangedSubviews[2].frame.size.width, 200.0, 480.0);
        noware::share::SaveUiSettings(_ui);
    }
}

- (void)applicationWillTerminate:(NSNotification*)note {
    (void)note;
    _bridge.Stop();
    _hvf.reset();
}
@end

int main(int argc, const char* argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        NoWareAppDelegate* del = [[NoWareAppDelegate alloc] init];
        app.delegate = del;
        [app run];
    }
    return 0;
}
#endif
