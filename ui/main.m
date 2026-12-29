// The window, and nothing else: it draws agent events and forwards clicks.
// Everything the app decides or does is in core/, in C.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include "../core/live.h"
#include "../core/agent.h"
#include "../core/chats.h"
#include "../core/md.h"
#include "../core/server.h"
#include "../core/tools.h"

static NSString *str(const char *s) { return s ? ([NSString stringWithUTF8String:s] ?: @"") : @""; }
static NSString *strOrNil(const char *s) { return s ? str(s) : nil; }
static NSFont *mono(void) { return [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular]; }

#pragma mark - Building blocks

@interface Flipped : NSView
@end
@implementation Flipped
- (BOOL)isFlipped { return YES; }
@end

static NSTextField *label(NSString *s, NSFont *font, NSColor *color) {
    NSTextField *l = [NSTextField wrappingLabelWithString:s];
    l.font = font;
    l.textColor = color;
    [l setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    return l;
}
static NSTextField *oneLine(NSString *s, NSFont *font, NSColor *color) {
    NSTextField *l = [NSTextField labelWithString:s];
    l.font = font;
    l.textColor = color;
    l.lineBreakMode = NSLineBreakByTruncatingTail;
    return l;
}
static NSImage *symbol(NSString *name, NSString *about) {
    return [NSImage imageWithSystemSymbolName:name accessibilityDescription:about] ?: [NSImage imageWithSystemSymbolName:@"terminal" accessibilityDescription:about];
}
// The icon of a harness: an SF Symbol, or the bundle id of an installed app, which lends its own.
static NSImage *harnessIcon(NSString *name, NSString *about) {
    NSImage *im = [NSImage imageWithSystemSymbolName:name accessibilityDescription:about];
    NSURL *app = im || !name.length ? nil : [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:name];
    if (!app) return im ?: symbol(@"app.dashed", about);
    im = [[NSWorkspace.sharedWorkspace iconForFile:app.path] copy];
    im.size = NSMakeSize(16, 16);
    im.accessibilityDescription = about;
    return im;
}
static NSStackView *column(CGFloat gap) {
    NSStackView *s = [NSStackView new];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = gap;
    s.translatesAutoresizingMaskIntoConstraints = NO;
    return s;
}
static void addWide(NSStackView *s, NSView *v) {
    [s addArrangedSubview:v];
    [v.widthAnchor constraintEqualToAnchor:s.widthAnchor].active = YES;
}
static void pin(NSView *v, NSView *to, CGFloat x, CGFloat y) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
        [v.leadingAnchor constraintEqualToAnchor:to.leadingAnchor constant:x], [v.trailingAnchor constraintEqualToAnchor:to.trailingAnchor constant:-x],
        [v.topAnchor constraintEqualToAnchor:to.topAnchor constant:y], [v.bottomAnchor constraintEqualToAnchor:to.bottomAnchor constant:-y]]];
}
static NSBox *card(NSView *content, CGFloat x, CGFloat y) {
    NSBox *b = [NSBox new];
    b.boxType = NSBoxCustom;
    b.cornerRadius = 9;
    b.borderColor = NSColor.separatorColor;
    b.fillColor = NSColor.controlBackgroundColor;
    b.contentViewMargins = NSZeroSize;
    b.translatesAutoresizingMaskIntoConstraints = NO;
    NSView *inner = [NSView new];
    b.contentView = inner;
    [inner addSubview:content];
    pin(content, inner, x, y);
    pin(inner, b, 0, 0);
    return b;
}

// Wrapped monospaced text, as tall as its content up to a limit, then it scrolls.
@interface CodeView : NSScrollView
@property(nonatomic) NSString *code;
@end
@implementation CodeView { NSTextView *_text; NSLayoutConstraint *_height; }
- (instancetype)initWithTint:(NSColor *)tint {
    self = [super initWithFrame:NSMakeRect(0, 0, 400, 40)];
    _text = [[NSTextView alloc] initWithFrame:self.bounds];
    _text.editable = NO;
    _text.richText = NO;
    _text.font = mono();
    _text.textColor = NSColor.labelColor;
    _text.drawsBackground = NO;
    _text.textContainerInset = NSMakeSize(6, 7);
    _text.verticallyResizable = YES;
    _text.autoresizingMask = NSViewWidthSizable;
    _text.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
    _text.textContainer.widthTracksTextView = YES;
    self.documentView = _text;
    self.hasVerticalScroller = YES;
    self.autohidesScrollers = YES;
    self.backgroundColor = tint ?: NSColor.quaternarySystemFillColor;
    self.wantsLayer = YES;
    self.layer.cornerRadius = 6;
    self.translatesAutoresizingMaskIntoConstraints = NO;
    _height = [self.heightAnchor constraintEqualToConstant:30];
    _height.active = YES;
    return self;
}
- (void)setCode:(NSString *)code {
    if ([code isEqualToString:_text.string]) return;
    NSUInteger old = _text.string.length;
    if (old && [code hasPrefix:_text.string])    // streaming: only lay out the new part
        [_text.textStorage appendAttributedString:[[NSAttributedString alloc] initWithString:[code substringFromIndex:old]
            attributes:@{NSFontAttributeName: mono(), NSForegroundColorAttributeName: NSColor.labelColor}]];
    else _text.string = code;
    self.needsLayout = YES;
}
- (NSString *)code { return _text.string; }
- (void)layout {
    [super layout];
    [_text.layoutManager ensureLayoutForTextContainer:_text.textContainer];
    CGFloat h = MIN(280, ceil([_text.layoutManager usedRectForTextContainer:_text.textContainer].size.height) + 14);
    if (fabs(h - _height.constant) > 0.5) _height.constant = h;
}
// Pass the wheel on when there is nothing to scroll here.
- (void)scrollWheel:(NSEvent *)e {
    if (_text.frame.size.height <= self.contentSize.height + 1) [self.nextResponder scrollWheel:e];
    else [super scrollWheel:e];
}
@end

static NSAttributedString *inlineMarkdown(NSString *s, NSFont *font) {
    NSAttributedStringMarkdownParsingOptions *o = [NSAttributedStringMarkdownParsingOptions new];
    o.interpretedSyntax = NSAttributedStringMarkdownInterpretedSyntaxInlineOnlyPreservingWhitespace;
    o.failurePolicy = NSAttributedStringMarkdownParsingFailureReturnPartiallyParsedIfPossible;
    NSMutableAttributedString *a = [[[NSAttributedString alloc] initWithMarkdownString:s options:o baseURL:nil error:nil] mutableCopy]
        ?: [[NSMutableAttributedString alloc] initWithString:s];
    NSRange all = NSMakeRange(0, a.length);
    [a addAttributes:@{NSFontAttributeName: font, NSForegroundColorAttributeName: NSColor.labelColor} range:all];
    [a enumerateAttribute:NSInlinePresentationIntentAttributeName inRange:all options:0 usingBlock:^(NSNumber *v, NSRange r, BOOL *stop) {
        (void)stop;
        NSInlinePresentationIntent i = v.unsignedIntegerValue;
        NSFont *f = font;
        if (i & NSInlinePresentationIntentCode) f = [NSFont monospacedSystemFontOfSize:font.pointSize - 1 weight:NSFontWeightRegular];
        if (i & NSInlinePresentationIntentStronglyEmphasized) f = [NSFontManager.sharedFontManager convertFont:f toHaveTrait:NSBoldFontMask];
        if (i & NSInlinePresentationIntentEmphasized) f = [NSFontManager.sharedFontManager convertFont:f toHaveTrait:NSItalicFontMask];
        [a addAttribute:NSFontAttributeName value:f range:r];
    }];
    [a enumerateAttribute:NSLinkAttributeName inRange:all options:0 usingBlock:^(id v, NSRange r, BOOL *stop) {
        (void)stop;
        NSURL *u = [v isKindOfClass:NSURL.class] ? v : nil;
        if (v && ![@[@"http", @"https"] containsObject:u.scheme.lowercaseString ?: @""]) [a removeAttribute:NSLinkAttributeName range:r];
    }];
    return a;
}

#pragma mark - Transcript rows

// A copy of an agent_event that can cross threads.
@interface Event : NSObject
@property event_type type; @property int number; @property item_kind kind; @property append_field field; @property tool_status status;
@property NSString *text, *name, *title, *detail, *oldText, *freshText, *output;
@property NSArray *files;
@property NSArray<NSString *> *options; @property BOOL multiple;
@property BOOL busy; @property int tokens;
@end
@implementation Event
@end

@interface Row : NSObject
@property NSView *view;
@property BOOL waiting, asking;                  // for a permission, for an answer
@property NSString *running;                     // "bash npm test" while it runs
- (void)append:(NSString *)s field:(append_field)f;
- (void)update:(Event *)e;
- (void)settle;                                  // something came after it
@end
@implementation Row
- (void)settle {}
- (void)append:(NSString *)s field:(append_field)f { (void)s; (void)f; }
- (void)update:(Event *)e { (void)e; }
@end

static NSView *fileView(NSString *name, NSImage *image, CGFloat maxSide) {
    if (!image) {
        NSTextField *l = oneLine([@"📄 " stringByAppendingString:name], [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor);
        [l.widthAnchor constraintLessThanOrEqualToConstant:220].active = YES;
        return l;
    }
    NSImageView *v = [NSImageView imageViewWithImage:image];
    v.imageScaling = NSImageScaleProportionallyUpOrDown;
    v.toolTip = name;
    v.accessibilityLabel = name;
    [v unregisterDraggedTypes];
    CGFloat k = MIN(1, maxSide / MAX(1, MAX(image.size.width, image.size.height)));
    // Smaller in a narrow window, always in proportion.
    for (int i = 0; i < 2; i++) [v setContentCompressionResistancePriority:1 forOrientation:(NSLayoutConstraintOrientation)i];
    NSLayoutConstraint *w = [v.widthAnchor constraintEqualToConstant:MAX(1, image.size.width * k)];
    w.priority = 490;
    w.active = YES;
    [v.heightAnchor constraintEqualToAnchor:v.widthAnchor multiplier:MAX(1, image.size.height) / MAX(1, image.size.width)].active = YES;
    return v;
}

@interface AssistantRow : Row
@end
@implementation AssistantRow { NSStackView *_all, *_body; NSButton *_toggle; NSTextField *_reasoning; NSMutableString *_text, *_think; BOOL _chosen; }
- (instancetype)init {
    self = [super init];
    _text = [NSMutableString new];
    _think = [NSMutableString new];
    _all = column(6);
    _body = column(8);
    _toggle = [NSButton buttonWithTitle:@"Reasoning" target:self action:@selector(toggle)];
    _toggle.bezelStyle = NSBezelStyleDisclosure;
    [_toggle setButtonType:NSButtonTypePushOnPushOff];
    _toggle.title = @"";
    _toggle.accessibilityLabel = @"Show reasoning";
    NSStackView *head = [NSStackView stackViewWithViews:@[_toggle, oneLine(@"Reasoning", [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor)]];
    head.spacing = 4;
    head.hidden = YES;
    _reasoning = label(@"", [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor);
    _reasoning.hidden = YES;
    [_all addArrangedSubview:head];
    addWide(_all, _reasoning);
    addWide(_all, _body);
    self.view = _all;
    return self;
}
- (void)settle { if (!_chosen) { _toggle.state = NSControlStateValueOff; _reasoning.hidden = YES; } }
- (void)toggle { _chosen = YES; _reasoning.hidden = _toggle.state != NSControlStateValueOn; }
- (void)append:(NSString *)s field:(append_field)f {
    if (f == FIELD_REASONING) {
        [_think appendString:s];
        _reasoning.stringValue = _think;
        _all.arrangedSubviews[0].hidden = NO;
    } else if (f == FIELD_TEXT) {
        [_text appendString:s];
        [self render];
    }
    if (!_chosen) {                              // open while thinking, folded once the answer starts
        BOOL open = _think.length && !_text.length;
        _toggle.state = open ? NSControlStateValueOn : NSControlStateValueOff;
        _reasoning.hidden = !open;
    }
}
- (void)place:(id)content at:(NSUInteger)i {
    Class want = [content isKindOfClass:NSString.class] ? CodeView.class : NSTextField.class;
    NSView *v = i < _body.arrangedSubviews.count ? _body.arrangedSubviews[i] : nil;
    if (v && ![v isKindOfClass:want]) {
        while (_body.arrangedSubviews.count > i) [_body.arrangedSubviews.lastObject removeFromSuperview];
        v = nil;
    }
    if (!v) {
        if (want == CodeView.class) v = [[CodeView alloc] initWithTint:nil];
        else {
            NSTextField *l = label(@"", [NSFont systemFontOfSize:13.5], NSColor.labelColor);
            l.allowsEditingTextAttributes = YES; // keeps styles and links alive on click
            v = l;
        }
        addWide(_body, v);
    }
    if (want == CodeView.class) ((CodeView *)v).code = content;
    else if (![((NSTextField *)v).attributedStringValue isEqualToAttributedString:content]) ((NSTextField *)v).attributedStringValue = content;
}
- (void)render {
    const char *p = _text.UTF8String;
    md_block b;
    NSUInteger n = 0;
    NSFont *font = [NSFont systemFontOfSize:13.5];
    NSMutableAttributedString *run = [NSMutableAttributedString new];
    while (md_next(&p, &b)) {
        NSString *s = [[NSString alloc] initWithBytes:b.start length:b.len encoding:NSUTF8StringEncoding] ?: @"";
        if (b.type == MD_CODE) {
            if (run.length) { [self place:run at:n++]; run = [NSMutableAttributedString new]; }
            [self place:s at:n++];
            continue;
        }
        if (!run.length && !s.length) continue;
        if (run.length) [run.mutableString appendString:@"\n"];
        if (b.type == MD_BULLET) s = [@"•  " stringByAppendingString:s];
        [run appendAttributedString:b.type == MD_TABLE
            ? [[NSAttributedString alloc] initWithString:s attributes:@{NSFontAttributeName: mono(), NSForegroundColorAttributeName: NSColor.labelColor}]
            : inlineMarkdown(s, b.type == MD_HEADING ? [NSFont boldSystemFontOfSize:15] : font)];
    }
    while (run.length && [run.string hasSuffix:@"\n"]) [run deleteCharactersInRange:NSMakeRange(run.length - 1, 1)];
    if (run.length) [self place:run at:n++];
}
@end

@interface ToolRow : Row
@property(copy) void (^answer)(BOOL allow);
@end
@implementation ToolRow {
    NSBox *_box; NSButton *_toggle, *_yes, *_no; NSTextField *_name, *_title, *_state, *_question;
    CodeView *_detail, *_old, *_fresh, *_output; NSStackView *_body, *_ask, *_pictures; NSMutableString *_draft; BOOL _chosen;
}
- (instancetype)init {
    self = [super init];
    _draft = [NSMutableString new];
    _toggle = [NSButton buttonWithTitle:@"" target:self action:@selector(toggle)];
    _toggle.bezelStyle = NSBezelStyleDisclosure;
    [_toggle setButtonType:NSButtonTypePushOnPushOff];
    _toggle.accessibilityLabel = @"Show details";
    _name = oneLine(@"", [NSFont boldSystemFontOfSize:13], NSColor.labelColor);
    _title = oneLine(@"", mono(), NSColor.labelColor);
    _state = oneLine(@"", [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor);
    [_title setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_title setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *head = [NSStackView stackViewWithViews:@[_toggle, _name, _title, _state]];
    _detail = [[CodeView alloc] initWithTint:nil];
    _old = [[CodeView alloc] initWithTint:[NSColor.systemRedColor colorWithAlphaComponent:0.14]];
    _fresh = [[CodeView alloc] initWithTint:[NSColor.systemGreenColor colorWithAlphaComponent:0.14]];
    _output = [[CodeView alloc] initWithTint:nil];
    _body = column(6);
    for (NSView *v in @[_detail, _old, _fresh, _output]) addWide(_body, v);
    _question = label(@"", [NSFont systemFontOfSize:13], NSColor.labelColor);
    [_question setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    // No key equivalents: Return in the message box must never approve a command.
    _no = [NSButton buttonWithTitle:@"Deny" target:self action:@selector(refuse)];
    _yes = [NSButton buttonWithTitle:@"Allow" target:self action:@selector(allow)];
    _yes.bezelColor = NSColor.controlAccentColor;
    _ask = [NSStackView stackViewWithViews:@[_question, _no, _yes]];
    NSStackView *all = column(8);
    addWide(all, head);
    _pictures = column(6);
    _pictures.hidden = YES;
    addWide(all, _body);
    addWide(all, _pictures);                     // always in sight, unlike the text
    addWide(all, _ask);
    _box = card(all, 11, 9);
    self.view = _box;
    return self;
}
- (void)toggle { _chosen = YES; _body.hidden = _toggle.state != NSControlStateValueOn; }
- (void)reply:(BOOL)ok { _yes.enabled = _no.enabled = NO; if (self.answer) self.answer(ok); }
- (void)allow { [self reply:YES]; }
- (void)refuse { [self reply:NO]; }
static void fill(CodeView *v, NSString *s) { v.hidden = !s.length; v.code = s ?: @""; }
- (void)append:(NSString *)s field:(append_field)f {
    if (f != FIELD_DRAFT) return;
    [_draft appendString:s];
    fill(_detail, _draft);
}
- (void)update:(Event *)e {
    static NSString *const names[] = {@"writing", @"waiting for your ok", @"running", @"done", @"error", @"denied"};
    BOOL bad = e.status == TOOL_FAILED || e.status == TOOL_DENIED, waiting = e.status == TOOL_WAITING;
    self.running = e.status == TOOL_RUNNING ? [NSString stringWithFormat:@"%@ %@", e.name, e.title] : nil;
    _name.stringValue = e.name;
    _title.stringValue = e.title;
    _state.stringValue = names[e.status];
    _state.textColor = bad ? NSColor.systemRedColor : waiting ? NSColor.controlAccentColor : NSColor.secondaryLabelColor;
    _box.borderColor = waiting ? NSColor.controlAccentColor : NSColor.separatorColor;
    fill(_detail, e.status == TOOL_DRAFTING ? _draft : e.detail);
    fill(_old, e.oldText);
    fill(_fresh, e.freshText);
    fill(_output, e.output);
    _ask.hidden = !waiting;
    if (e.files.count && !_pictures.arrangedSubviews.count)
        for (NSArray *f in e.files) if (f[1] != NSNull.null) [_pictures addArrangedSubview:fileView(@"Model", f[1], 420)];
    _pictures.hidden = !_pictures.arrangedSubviews.count;
    self.waiting = waiting;
    _question.stringValue = [e.name isEqualToString:@"bash"] ? @"Run this command? It gets the permissions of your user."
        : [@[@"write", @"edit"] containsObject:e.name] ? @"Change this file?" : [NSString stringWithFormat:@"Use %@? It gets the permissions of your user.", e.name];
    if (waiting) { _body.hidden = NO; _toggle.state = NSControlStateValueOn; } // never ask about hidden content
    else if (!_chosen) {
        BOOL open = e.status == TOOL_DRAFTING || e.status == TOOL_FAILED;
        _toggle.state = open ? NSControlStateValueOn : NSControlStateValueOff;
        _body.hidden = !open;
    }
}
@end

// A question from the model: options to pick, always with room for another answer.
@interface AskRow : Row <NSTextFieldDelegate>
@property(copy) void (^answer)(unsigned picked, NSString *other);
@property(copy) void (^skip)(void);
@end
@implementation AskRow { NSStackView *_all, *_choices, *_buttons; NSTextField *_question, *_said, *_other; NSButton *_own, *_ok, *_leave; NSMutableArray<NSButton *> *_picks; NSBox *_box; BOOL _multiple; }
- (instancetype)init {
    self = [super init];
    _picks = [NSMutableArray new];
    _question = label(@"", [NSFont boldSystemFontOfSize:13.5], NSColor.labelColor);
    _choices = column(8);
    _said = label(@"", [NSFont systemFontOfSize:13], NSColor.secondaryLabelColor);
    _leave = [NSButton buttonWithTitle:@"You Decide" target:self action:@selector(leave)];
    _leave.toolTip = @"Leave the choice to the model";
    _ok = [NSButton buttonWithTitle:@"Answer" target:self action:@selector(reply)];
    _ok.bezelColor = NSColor.controlAccentColor;
    _buttons = [NSStackView stackViewWithViews:@[_ok, _leave]];
    _all = column(10);
    addWide(_all, _question);
    addWide(_all, _choices);
    addWide(_all, _said);
    [_all addArrangedSubview:_buttons];
    _box = card(_all, 14, 12);
    self.view = _box;
    return self;
}
- (NSButton *)pick:(NSString *)title multiple:(BOOL)multiple {
    NSButton *b = multiple ? [NSButton checkboxWithTitle:title target:self action:@selector(picked:)] : [NSButton radioButtonWithTitle:title target:self action:@selector(picked:)];
    b.font = [NSFont systemFontOfSize:13.5];
    b.cell.wraps = YES;
    b.cell.lineBreakMode = NSLineBreakByWordWrapping;
    [b setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    return b;
}
- (void)show:(Event *)e {
    _multiple = e.multiple;
    for (NSString *o in e.options) {
        NSButton *b = [self pick:o multiple:e.multiple];
        [_picks addObject:b];
        addWide(_choices, b);
    }
    _own = [self pick:@"Other:" multiple:e.multiple];
    [_own setContentCompressionResistancePriority:751 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_own setContentHuggingPriority:751 forOrientation:NSLayoutConstraintOrientationHorizontal];
    _other = [NSTextField textFieldWithString:@""];
    _other.placeholderString = @"Write your answer";
    _other.accessibilityLabel = @"Another answer";
    _other.font = [NSFont systemFontOfSize:13.5];
    _other.delegate = self;
    _other.target = self;
    _other.action = @selector(reply);            // Return
    _other.cell.sendsActionOnEndEditing = NO;
    [_other setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    addWide(_choices, [NSStackView stackViewWithViews:@[_own, _other]]);
    [self check];
}
- (void)picked:(NSButton *)b {
    if (!_multiple && b.state == NSControlStateValueOn) // "Other" is not in the same group for AppKit
        for (NSButton *o in [_picks arrayByAddingObject:_own]) if (o != b) o.state = NSControlStateValueOff;
    if (b == _own && b.state == NSControlStateValueOn) [b.window makeFirstResponder:_other];
    [self check];
}
- (void)controlTextDidChange:(NSNotification *)n {
    (void)n;
    BOOL text = [self otherText].length > 0;
    if (text != (_own.state == NSControlStateValueOn)) { _own.state = text ? NSControlStateValueOn : NSControlStateValueOff; [self picked:_own]; }
    [self check];
}
- (NSString *)otherText { return [_other.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]; }
- (void)check {
    BOOL any = NO, own = _own.state == NSControlStateValueOn;
    for (NSButton *b in _picks) if (b.state == NSControlStateValueOn) any = YES;
    _ok.enabled = self.asking && (own ? [self otherText].length > 0 : any);
}
- (void)close {
    for (NSButton *b in _picks) b.enabled = NO;
    _own.enabled = _other.enabled = _ok.enabled = _leave.enabled = NO;
}
- (void)reply {
    if (!_ok.enabled) return;
    unsigned picked = 0;
    for (NSUInteger i = 0; i < _picks.count; i++) if (_picks[i].state == NSControlStateValueOn) picked |= 1u << i;
    NSString *other = _own.state == NSControlStateValueOn ? [self otherText] : nil;
    [self close];
    if (self.answer) self.answer(picked, other);
}
- (void)leave { [self close]; if (self.skip) self.skip(); }
- (void)update:(Event *)e {
    BOOL ask = e.status == TOOL_WAITING;
    _question.stringValue = e.title.length ? e.title : @"Writing a question…";
    self.asking = ask;
    if (ask && !_picks.count) [self show:e];
    _choices.hidden = _buttons.hidden = !ask;
    NSString *said = e.output ?: @"";            // written for the model: say it to the user
    if ([said hasPrefix:@"The user leaves"]) said = @"You left the choice to the model.";
    for (NSString *verb in @[@"chose: ", @"wrote: "]) said = [said stringByReplacingOccurrencesOfString:[@"The user " stringByAppendingString:verb] withString:[@"You " stringByAppendingString:verb]];
    _said.stringValue = said;
    _said.hidden = !e.output.length;
    _box.borderColor = ask ? NSColor.controlAccentColor : NSColor.separatorColor;
    [self check];
}
@end

// While the model works: a dwarf star and its 4 planets. Core Animation moves it, not the app.
@interface StarView : NSView
@end
@implementation StarView { CALayer *_star; NSMutableArray<CALayer *> *_planets; }
- (instancetype)init {
    self = [super initWithFrame:NSMakeRect(0, 0, 34, 24)];
    self.wantsLayer = YES;
    self.translatesAutoresizingMaskIntoConstraints = NO;
    [self.widthAnchor constraintEqualToConstant:34].active = YES;
    [self.heightAnchor constraintEqualToConstant:24].active = YES;
    self.accessibilityElement = NO;
    _star = [CALayer layer];
    _star.bounds = CGRectMake(0, 0, 8, 8);
    _star.cornerRadius = 4;
    _star.position = CGPointMake(17, 12);
    _star.shadowOpacity = 0.9f;
    _star.shadowRadius = 3;
    _star.shadowOffset = CGSizeZero;
    [self.layer addSublayer:_star];
    _planets = [NSMutableArray new];
    for (int i = 0; i < 4; i++) {
        CALayer *p = [CALayer layer];
        p.bounds = CGRectMake(0, 0, 4, 4);
        p.cornerRadius = 2;
        p.position = [self at:i / 4.0];
        [self.layer addSublayer:p];
        [_planets addObject:p];
    }
    return self;
}
// A tilted orbit: near planets are larger and pass in front of the star.
- (CGPoint)at:(double)turn {
    double a = turn * 2 * M_PI, x = 13 * cos(a), y = 5 * sin(a), tilt = 0.35;
    return CGPointMake(17 + x * cos(tilt) - y * sin(tilt), 12 + x * sin(tilt) + y * cos(tilt));
}
- (BOOL)wantsUpdateLayer { return YES; }
- (void)updateLayer {
    _star.backgroundColor = _star.shadowColor = NSColor.systemOrangeColor.CGColor;
    for (CALayer *p in _planets) p.backgroundColor = NSColor.secondaryLabelColor.CGColor;
}
- (void)viewDidMoveToWindow { [super viewDidMoveToWindow]; [self run]; }
- (void)setHidden:(BOOL)h { super.hidden = h; [self run]; }
- (void)run {
    BOOL on = self.window && !self.hidden && !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    if (!on) { for (CALayer *l in [_planets arrayByAddingObject:_star]) [l removeAllAnimations]; return; }
    if (_star.animationKeys.count) return;
    for (int i = 0; i < 4; i++) {
        NSMutableArray *where = [NSMutableArray new], *size = [NSMutableArray new], *depth = [NSMutableArray new];
        for (int k = 0; k <= 48; k++) {
            double turn = i / 4.0 + k / 48.0, near = -sin(turn * 2 * M_PI);
            [where addObject:@([self at:turn])];
            [size addObject:@(1 + 0.35 * near)];
            [depth addObject:@(near > 0 ? 1 : -1)];
        }
        NSDictionary *parts = @{@"position": where, @"transform.scale": size, @"zPosition": depth};
        for (NSString *key in parts) {
            CAKeyframeAnimation *m = [CAKeyframeAnimation animationWithKeyPath:key];
            m.values = parts[key];
            m.duration = 2.4;
            m.repeatCount = HUGE_VALF;
            m.removedOnCompletion = NO;
            [_planets[(NSUInteger)i] addAnimation:m forKey:key];
        }
    }
    CABasicAnimation *beat = [CABasicAnimation animationWithKeyPath:@"transform.scale"];
    beat.fromValue = @0.85;
    beat.toValue = @1.15;
    beat.duration = 1.2;
    beat.autoreverses = YES;
    beat.repeatCount = HUGE_VALF;
    beat.removedOnCompletion = NO;
    [_star addAnimation:beat forKey:@"beat"];
}
@end

#pragma mark - Input

@protocol FileTarget
- (void)attachPasteboard:(NSPasteboard *)pb;
@end
static BOOL hasFiles(NSPasteboard *pb) {
    return [pb canReadObjectForClasses:@[NSURL.class] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}]
        || [pb availableTypeFromArray:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]] != nil;
}

@interface Composer : NSTextView
@property(weak) id<FileTarget> target;
@end
@implementation Composer
// Leave drops to the window, which attaches files instead of typing their path.
- (void)updateDragTypeRegistration { [self unregisterDraggedTypes]; }
- (void)paste:(id)sender {
    NSPasteboard *pb = NSPasteboard.generalPasteboard;
    BOOL text = [pb availableTypeFromArray:@[NSPasteboardTypeString]] != nil;
    BOOL file = [pb canReadObjectForClasses:@[NSURL.class] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (file || (hasFiles(pb) && !text)) [self.target attachPasteboard:pb];
    else [self pasteAsPlainText:sender];
}
- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)i {
    return (i.action == @selector(paste:) && hasFiles(NSPasteboard.generalPasteboard)) || [super validateUserInterfaceItem:i];
}
@end

@interface DropView : NSView
@property(weak) id<FileTarget> target;
@end
@implementation DropView { NSBox *_veil; }
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    if (!hasFiles(info.draggingPasteboard)) return NSDragOperationNone;
    if (!_veil) {
        NSTextField *l = oneLine(@"Drop to attach", [NSFont systemFontOfSize:20], NSColor.labelColor);
        NSView *v = [NSView new];
        [v addSubview:l];
        l.translatesAutoresizingMaskIntoConstraints = NO;
        [l.centerXAnchor constraintEqualToAnchor:v.centerXAnchor].active = YES;
        [l.centerYAnchor constraintEqualToAnchor:v.centerYAnchor].active = YES;
        _veil = card(v, 0, 0);
        _veil.borderColor = NSColor.controlAccentColor;
        _veil.borderWidth = 2;
        _veil.fillColor = [NSColor.windowBackgroundColor colorWithAlphaComponent:0.9];
    }
    [self addSubview:_veil];
    pin(_veil, self, 10, 10);
    return NSDragOperationCopy;
}
- (void)draggingExited:(id<NSDraggingInfo>)info { (void)info; [_veil removeFromSuperview]; }
- (void)draggingEnded:(id<NSDraggingInfo>)info { (void)info; [_veil removeFromSuperview]; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info { [self.target attachPasteboard:info.draggingPasteboard]; return YES; }
@end

// An attachment waiting to be sent.
@interface Pending : NSObject { @public attachment file; }
@property NSImage *image;
@end
@implementation Pending
- (void)dealloc { attach_free(&file); }
@end

#pragma mark - Application

@class App;
// One open chat: its agent and what it shows. The C side holds it, so it outlives any event still in flight.
@interface Chat : NSObject
@property(weak) App *app;
@property agent *agent;
@property NSStackView *log;
@property NSMutableDictionary<NSNumber *, Row *> *rows;
@property NSStackView *tail; @property NSTextField *doing; // the star, at the end of the log
@property BOOL busy; @property int tokens;
@property(readonly) NSString *file;              // nil until saved
@end
@implementation Chat
- (instancetype)init {
    self = [super init];
    _rows = [NSMutableDictionary new];
    _log = column(14);
    _doing = oneLine(@"", [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor);
    _tail = [NSStackView stackViewWithViews:@[[StarView new], _doing]];
    _tail.hidden = YES;
    [_log addArrangedSubview:_tail];
    return self;
}
- (NSString *)file { return _agent ? strOrNil(agent_file(_agent)) : nil; }
- (void)add:(NSView *)v {
    [_log insertArrangedSubview:v atIndex:_log.arrangedSubviews.count - 1];
    [v.widthAnchor constraintEqualToAnchor:_log.widthAnchor].active = YES;
}
- (void)clear {
    for (NSView *v in _log.arrangedSubviews.copy) if (v != _tail) [v removeFromSuperview];
    [_rows removeAllObjects];
}
- (void)close { agent_free(_agent); _agent = NULL; } // no events after this
@end

// A line of the list on the left: a folder, or a chat in it.
@interface SideItem : NSObject
@property NSString *file, *folder, *title, *harness; @property NSDate *when; // file nil: a folder
@end
@implementation SideItem
@end

#include "harnesses.m"

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextViewDelegate, NSToolbarDelegate, NSMenuDelegate, NSMenuItemValidation, NSTableViewDataSource, NSTableViewDelegate, FileTarget>
- (void)handle:(Event *)e from:(Chat *)c;
@end

static void onEvent(void *ctx, const agent_event *e) {
    @autoreleasepool {
        Chat *b = (__bridge Chat *)ctx;
        Event *c = [Event new];
        c.type = e->type; c.number = e->id; c.kind = e->kind; c.field = e->field; c.status = e->status;
        c.text = str(e->text); c.name = str(e->name); c.title = str(e->title);
        c.detail = strOrNil(e->detail); c.oldText = strOrNil(e->old_text); c.freshText = strOrNil(e->new_text); c.output = strOrNil(e->output);
        c.busy = e->busy; c.tokens = e->tokens; c.multiple = e->multiple;
        NSMutableArray *options = [NSMutableArray new];
        for (size_t i = 0; i < e->option_count; i++) [options addObject:str(e->options[i])];
        c.options = options;
        NSMutableArray *files = [NSMutableArray new];
        for (size_t i = 0; i < e->file_count; i++) {
            const attachment *f = &e->files[i];
            NSImage *im = f->kind == ATTACH_IMAGE ? [[NSImage alloc] initWithData:[NSData dataWithBytes:f->data length:f->len]] : nil;
            [files addObject:@[str(f->name), im ?: NSNull.null]];
        }
        c.files = files;
        dispatch_async(dispatch_get_main_queue(), ^{ [b.app handle:c from:b]; });
    }
}

static int envInt(const char *name, int def) { const char *s = getenv(name); int v = s ? atoi(s) : 0; return v > 0 ? v : def; }

@implementation App {
    NSWindow *_window; DropView *_root; NSScrollView *_scroll; NSStackView *_fileRow; Composer *_input; NSTextField *_hint;
    NSSplitViewController *_split; NSTableView *_side; NSArray<SideItem *> *_list; NSMutableSet<NSString *> *_news; BOOL _listing; NSString *_chatsDir;
    NSTextField *_empty, *_error, *_folder; NSPopUpButton *_harness; Harnesses *_harnesses; NSDictionary<NSString *, NSArray<NSString *> *> *_known; NSStackView *_start; NSButton *_send, *_attach; NSLayoutConstraint *_inputHeight;
    NSPopover *_settings; NSSegmentedControl *_level; NSButton *_autoEdit; NSTextView *_opening; NSTextField *_openingTitle, *_openingNote, *_levelNote;
    NSMutableArray<Pending *> *_files;
    Chat *_chat, *_working; BOOL _stick; int _port, _context; NSDate *_since; // the chat on screen; the one using the model, maybe the same
    model_info _model; pid_t _server; BOOL _startTried, _blocked; NSDate *_started; NSMutableArray<NSString *> *_later; NSString *_problem, *_logPath; // _server belongs to _bg
    dispatch_queue_t _bg, _io, _watch;
    live_info _live, _sampling; BOOL _sampleRunning, _sampled; int _skipped; NSString *_doing; // _sampling belongs to _watch
    NSProgressIndicator *_spin, *_read; NSTextField *_dot, *_state, *_metrics, *_details; NSButton *_more; NSView *_bar;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    _port = envInt("DS4_PORT", 8000);
    _context = envInt("DS4_CTX", 32768);
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"think": @(THINK_HIGH), @"opening": @"", @"autoEdit": @YES}];
    _chatsDir = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/ds4-gui/chats"];
    harness_dirs([NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"harnesses"].fileSystemRepresentation,
        [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/ds4-gui/harnesses"].fileSystemRepresentation);
    _files = [NSMutableArray new];
    _stick = YES;
    _bg = dispatch_queue_create("server", DISPATCH_QUEUE_SERIAL);
    _io = dispatch_queue_create("files", DISPATCH_QUEUE_SERIAL);
    _watch = dispatch_queue_create("live", DISPATCH_QUEUE_SERIAL);
    NSString *logs = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/ds4-gui"];
    [NSFileManager.defaultManager createDirectoryAtPath:logs withIntermediateDirectories:YES attributes:nil error:nil];
    _logPath = [logs stringByAppendingPathComponent:@"ds4-server.log"];
    [self buildMenu];
    [self buildWindow];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ tool_path(); }); // warm it up for the first command
    [NSApp activateIgnoringOtherApps:YES];

    NSArray *args = NSProcessInfo.processInfo.arguments;
    NSString *folder = args.count > 1 && [args[1] hasPrefix:@"/"] ? args[1] : [NSUserDefaults.standardUserDefaults stringForKey:@"folder"];
    if (!folder || ![self openFolder:folder]) [self chooseFolder:nil];
    [self poll];
    [NSTimer scheduledTimerWithTimeInterval:2 target:self selector:@selector(poll) userInfo:nil repeats:YES];
    [self sample];
    [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(sample) userInfo:nil repeats:YES];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { (void)a; return YES; }
- (void)applicationWillTerminate:(NSNotification *)n {
    (void)n;
    [_working close];
    if (_chat != _working) [_chat close];
    dispatch_sync(_bg, ^{ server_stop(self->_server); self->_server = 0; }); // only the server started here
}

// Files and folders dropped on the Dock icon.
- (void)application:(NSApplication *)a openURLs:(NSArray<NSURL *> *)urls {
    (void)a;
    for (NSURL *u in urls) {
        NSNumber *dir = nil;
        [u getResourceValue:&dir forKey:NSURLIsDirectoryKey error:nil];
        if (!u.isFileURL) continue;
        if (!dir.boolValue && _model.online) [self load:u.path data:nil];
        else if (!dir.boolValue) {               // dropped while starting: attach once the model answers
            if (!_later) _later = [NSMutableArray new];
            [_later addObject:u.path];
        }
        else [self openFolder:u.path];
    }
}

#pragma mark Model server

- (NSString *)serverFolder {
    const char *env = getenv("DS4_DIR");
    NSString *beside = [[NSBundle.mainBundle.bundlePath stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
    for (NSString *d in @[str(env), [NSUserDefaults.standardUserDefaults stringForKey:@"ds4"] ?: @"", [beside stringByAppendingPathComponent:@"ds4"],
                          [NSHomeDirectory() stringByAppendingPathComponent:@"Documents/ds4"]])
        if (d.length && server_dir_valid(d.fileSystemRepresentation)) return d;
    return nil;
}
// The one chosen in the menu, or nil for the default of ds4.
- (NSString *)modelPath {
    NSString *p = [NSUserDefaults.standardUserDefaults stringForKey:@"model"];
    return p.length && [NSFileManager.defaultManager isReadableFileAtPath:p] ? p : nil;
}
- (void)poll {
    if (_working) return;
    dispatch_async(_bg, ^{
        model_info m;
        NSString *problem = nil;
        if (!server_probe(self->_port, &m)) {
            if (self->_server && !server_alive(self->_server)) {
                char *last = server_log_tail(self->_logPath.fileSystemRepresentation, 1);
                problem = [NSString stringWithFormat:@"ds4-server quit: %@", str(last)];
                free(last);
                self->_server = 0;
            } else if (!self->_server && !self->_startTried) {
                self->_startTried = YES;
                NSString *dir = [self serverFolder];
                char err[ERR_MAX] = "";
                if (!dir) problem = @"ds4 not found: choose its folder in the Model menu.";
                else if (!(self->_server = server_start([NSBundle.mainBundle pathForAuxiliaryExecutable:@"ds4-server"].fileSystemRepresentation, dir.fileSystemRepresentation, [self modelPath].fileSystemRepresentation, self->_port, self->_context, self->_logPath.fileSystemRepresentation, err)))
                    problem = str(err);
                self->_started = [NSDate date];
            }
        }
        BOOL starting = self->_server != 0;
        // ds4-server logs at once, unless macOS holds it until the user answers a permission request.
        BOOL blocked = starting && !m.online && -self->_started.timeIntervalSinceNow > 4
            && ![NSFileManager.defaultManager attributesOfItemAtPath:self->_logPath error:nil].fileSize;
        dispatch_async(dispatch_get_main_queue(), ^{
            self->_model = m;
            self->_blocked = blocked;
            if (m.online) {
                for (NSString *path in self->_later) [self load:path data:nil];
                self->_later = nil;
            }
            if (problem) self->_problem = problem;
            if (m.online || (starting && !problem)) self->_problem = nil;
            [self refresh];
        });
    });
}
- (void)restartServer:(id)sender {
    (void)sender;
    dispatch_async(_bg, ^{ if (!self->_server) self->_startTried = NO; });
    _problem = nil;
    [self poll];
}
// The conversation stays: the new model reads it again with the next message.
- (void)chooseModel:(NSMenuItem *)item {
    if (_working) { [self fail:@"The agent is working: press Stop before changing model."]; return; }
    NSString *path = item.representedObject;
    BOOL running = _model.online && !strcmp(_live.model, path.fileSystemRepresentation), linked = item.tag;
    model_info before = _model;
    if (!running) { _model = (model_info){0}; _problem = nil; [self refresh]; }
    dispatch_async(_bg, ^{
        model_info m;
        if (!self->_server && !running && server_probe(self->_port, &m)) {
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_model = before;
                [self fail:@"Another program started this ds4-server: quit it there, then choose the model."];
                [self refresh];
            });
            return;
        }
        // The default follows ds4flash.gguf, which download_model.sh moves.
        if (linked) [NSUserDefaults.standardUserDefaults removeObjectForKey:@"model"];
        else [NSUserDefaults.standardUserDefaults setObject:path forKey:@"model"];
        if (running) return;
        server_stop(self->_server);
        self->_server = 0;
        self->_startTried = NO;
        dispatch_async(dispatch_get_main_queue(), ^{ [self poll]; });
    });
}
- (void)menuNeedsUpdate:(NSMenu *)menu {
    for (NSMenuItem *i in menu.itemArray) if (i.action == @selector(chooseModel:) || !i.action) [menu removeItem:i];
    NSString *dir = [self serverFolder], *chosen = [self modelPath];
    model_file *files = xcalloc(64, sizeof *files);
    int n = dir ? server_models(dir.fileSystemRepresentation, files, 64) : 0;
    for (int k = 0; k < n; k++) {
        NSString *path = str(files[k].path);
        NSString *size = [NSString stringWithFormat:@"%.1f GB", files[k].size / 1e9];
        NSMenuItem *i = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"%@  (%@)", str(files[k].name), size] action:@selector(chooseModel:) keyEquivalent:@""];
        i.representedObject = path;
        i.tag = files[k].linked;
        BOOL on = _model.online && *_live.model ? !strcmp(_live.model, files[k].path) : chosen ? [chosen isEqualToString:path] : files[k].linked;
        i.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        [menu insertItem:i atIndex:k];
    }
    if (!n) [menu insertItem:[[NSMenuItem alloc] initWithTitle:dir ? @"No models in the gguf folder of ds4" : @"ds4 folder not found" action:nil keyEquivalent:@""] atIndex:0];
    [menu insertItem:NSMenuItem.separatorItem atIndex:MAX(1, n)];
    free(files);
}
- (void)chooseServer:(id)sender {
    NSOpenPanel *p = [self folderPanel:@"Choose the ds4 folder, the one with download_model.sh in it"];
    if ([p runModal] != NSModalResponseOK) return;
    if (!server_dir_valid(p.URL.fileSystemRepresentation)) { [self fail:@"That is not the ds4 folder: it has no ds4_server.c."]; return; }
    [NSUserDefaults.standardUserDefaults setObject:p.URL.path forKey:@"ds4"];
    [self restartServer:sender];
}

#pragma mark Conversation

- (NSOpenPanel *)folderPanel:(NSString *)message {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = YES;
    p.canChooseFiles = NO;
    p.canCreateDirectories = YES;
    p.message = message;
    p.prompt = @"Choose";
    return p;
}
- (void)chooseFolder:(id)sender {
    (void)sender;
    NSOpenPanel *p = [self folderPanel:@"Choose the project folder"];
    if ([p runModal] == NSModalResponseOK) [self openFolder:p.URL.path];
}
// A new chat there. One that is working goes on in the background.
- (BOOL)openFolder:(NSString *)path {
    char err[ERR_MAX] = "";
    Chat *c = [Chat new];
    c.app = self;
    if (!(c.agent = agent_new(path.fileSystemRepresentation, _port, onEvent, (__bridge void *)c, err))) { [self fail:str(err)]; return NO; }
    if (_chatsDir) agent_save_in(c.agent, _chatsDir.fileSystemRepresentation);
    agent_set_harness(c.agent, [self chosenHarness].UTF8String, err);
    [self show:c];
    return YES;
}
- (void)openChat:(NSString *)file {
    if ([file isEqualToString:_chat.file]) return;
    if ([file isEqualToString:_working.file]) { [self show:_working]; return; }
    char err[ERR_MAX] = "";
    Chat *c = [Chat new];
    c.app = self;
    c.agent = agent_open(file.fileSystemRepresentation, _port, onEvent, (__bridge void *)c, err);
    if (!c.agent) { [self showList]; [self fail:str(err)]; return; }
    [self show:c];
}
- (void)show:(Chat *)c {
    if (_chat != _working) [_chat close];        // it is on disk
    [_chat.log removeFromSuperview];
    _chat = c;
    if (c.file) [_news removeObject:c.file];
    NSView *doc = _scroll.documentView;
    [doc addSubview:c.log];
    [self spread:c.log in:doc];
    [NSLayoutConstraint activateConstraints:@[[c.log.centerXAnchor constraintEqualToAnchor:doc.centerXAnchor],
        [c.log.topAnchor constraintEqualToAnchor:doc.topAnchor constant:18], [c.log.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor constant:-14]]];
    NSString *folder = str(agent_root(c.agent));
    [NSUserDefaults.standardUserDefaults setObject:folder forKey:@"folder"];
    _window.title = folder.lastPathComponent;
    _folder.stringValue = folder;
    _window.representedURL = [NSURL fileURLWithPath:folder];
    [self selectHarness];
    _start.hidden = c.file != nil || c.rows.count;
    _stick = YES;
    [self fail:@""];
    [self showList];
    [self refresh];
}
- (void)newChat:(id)sender {
    (void)sender;
    if (_chat) [self openFolder:str(agent_root(_chat.agent))];
}
- (void)clearLog {
    [_chat clear];
    _start.hidden = NO;
    _stick = YES;
    [self fail:@""];
}
- (void)handle:(Event *)e from:(Chat *)c {
    if (!c.agent) return;                        // closed meanwhile
    Row *row = c.rows[@(e.number)];
    if (e.type == EV_STATUS) {
        BOOL ended = c.busy && !e.busy;
        c.busy = e.busy;
        c.tokens = e.tokens;
        if (ended) {
            if (c == _working) _working = nil;
            if (c != _chat) {
                if (c.file) [_news addObject:c.file];
                [c close];
            }
            [self readList];
        }
        [self refresh];
    } else if (e.type == EV_RESET) { c.tokens = 0; [c clear]; if (c == _chat) [self clearLog]; [self refresh]; }
    else if (e.type == EV_APPEND) [row append:e.text field:e.field];
    else {
        if (!row) {
            for (Row *old in c.rows.allValues) [old settle];
            row = [self rowFor:e in:c];
            c.rows[@(e.number)] = row;
            if (c == _chat) _start.hidden = YES;
            [c add:row.view];
        }
        [row update:e];
        [self refresh];
    }
}

#pragma mark List of chats

- (void)readList {
    chat_info *all = NULL;
    size_t n = _chatsDir ? chats_list(_chatsDir.fileSystemRepresentation, &all) : 0;
    NSMutableArray *list = [NSMutableArray new];
    for (size_t i = 0; i < n; i++) {
        SideItem *chat = [SideItem new], *folder = [SideItem new];
        chat.folder = folder.folder = str(all[i].folder);
        chat.file = str(all[i].file);
        chat.title = str(all[i].title);
        chat.harness = str(all[i].harness);
        chat.when = [NSDate dateWithTimeIntervalSince1970:all[i].when];
        if (!i || strcmp(all[i].folder, all[i - 1].folder)) [list addObject:folder];
        [list addObject:chat];
    }
    chats_free(all, n);
    _list = list;
    [self showList];
}
- (void)showList {
    NSString *now = _chat.file;
    NSUInteger at = now ? [_list indexOfObjectPassingTest:^BOOL(SideItem *i, NSUInteger k, BOOL *stop) { (void)k; (void)stop; return [i.file isEqualToString:now]; }] : NSNotFound;
    _listing = YES;
    [_side reloadData];
    if (at == NSNotFound) [_side deselectAll:nil];
    else [_side selectRowIndexes:[NSIndexSet indexSetWithIndex:at] byExtendingSelection:NO];
    _listing = NO;
}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { (void)t; return (NSInteger)_list.count; }
- (BOOL)tableView:(NSTableView *)t shouldSelectRow:(NSInteger)r { (void)t; return _list[(NSUInteger)r].file != nil; }
- (void)tableViewSelectionDidChange:(NSNotification *)n {
    (void)n;
    if (!_listing && _side.selectedRow >= 0) [self openChat:_list[(NSUInteger)_side.selectedRow].file];
}
- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)r {
    (void)t; (void)c;
    SideItem *i = _list[(NSUInteger)r];
    NSTableCellView *cell = [NSTableCellView new];
    NSImage *im = !i.file ? symbol(@"folder", @"Folder") : harnessIcon(_known[i.harness][1] ?: @"questionmark", _known[i.harness][0] ?: i.harness);
    NSImageView *icon = [NSImageView imageViewWithImage:im];
    icon.contentTintColor = NSColor.secondaryLabelColor;
    icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:i.file ? 10 : 11 weight:NSFontWeightRegular];
    [icon unregisterDraggedTypes];
    [icon.widthAnchor constraintEqualToConstant:18].active = YES;
    NSTextField *name = oneLine(i.file ? i.title : i.folder.lastPathComponent, i.file ? [NSFont systemFontOfSize:13] : [NSFont boldSystemFontOfSize:11], i.file ? NSColor.labelColor : NSColor.secondaryLabelColor);
    [name setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [name setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    cell.textField = name;
    NSStackView *line = [NSStackView stackViewWithViews:@[icon, name]];
    line.spacing = 5;
    if (!i.file) {
        NSButton *add = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"plus" accessibilityDescription:@"New chat in this folder"] target:self action:@selector(newChatThere:)];
        add.bordered = NO;
        add.tag = r;
        add.toolTip = [@"New chat in " stringByAppendingString:i.folder];
        [line addArrangedSubview:add];
        cell.toolTip = i.folder;
    } else {
        BOOL works = [i.file isEqualToString:_working.file], waits = NO;
        if (works) for (Row *row in _working.rows.allValues) if (row.waiting || row.asking) waits = YES;
        if (works || [_news containsObject:i.file]) {
            NSTextField *dot = oneLine(@"●", [NSFont systemFontOfSize:9], waits ? NSColor.systemOrangeColor : works ? NSColor.systemGreenColor : NSColor.controlAccentColor);
            dot.toolTip = dot.accessibilityLabel = waits ? @"Waiting for you" : works ? @"Working" : @"Finished";
            [line addArrangedSubview:dot];
        }
        cell.toolTip = [NSString stringWithFormat:@"%@\n%@", i.title, [NSDateFormatter localizedStringFromDate:i.when dateStyle:NSDateFormatterMediumStyle timeStyle:NSDateFormatterShortStyle]];
    }
    [cell addSubview:line];
    pin(line, cell, 2, 0);
    return cell;
}
- (void)newChatThere:(NSButton *)b { [self openFolder:_list[(NSUInteger)b.tag].folder]; }
- (SideItem *)clicked {
    NSInteger r = _side.clickedRow >= 0 ? _side.clickedRow : _side.selectedRow;
    return r >= 0 && r < (NSInteger)_list.count && _list[(NSUInteger)r].file ? _list[(NSUInteger)r] : nil;
}
- (void)deleteChat:(id)sender {
    (void)sender;
    SideItem *i = [self clicked];
    if (!i || [i.file isEqualToString:_working.file]) return;
    NSError *error = nil;
    if (![NSFileManager.defaultManager trashItemAtURL:[NSURL fileURLWithPath:i.file] resultingItemURL:nil error:&error]) { [self fail:error.localizedDescription]; return; }
    BOOL open = [i.file isEqualToString:_chat.file];
    [self readList];
    if (open && ![self openFolder:i.folder]) [self chooseFolder:nil];
}
- (NSView *)buildSide {
    _news = [NSMutableSet new];
    _side = [NSTableView new];
    NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:@"chat"];
    c.resizingMask = NSTableColumnAutoresizingMask;
    [_side addTableColumn:c];
    _side.headerView = nil;
    _side.style = NSTableViewStyleSourceList;
    _side.rowHeight = 26;
    _side.accessibilityLabel = @"Chats";
    _side.dataSource = self;
    _side.delegate = self;
    NSMenu *m = [NSMenu new];
    [m addItemWithTitle:@"Move Chat to Trash" action:@selector(deleteChat:) keyEquivalent:@""].target = self;
    _side.menu = m;
    NSScrollView *s = [NSScrollView new];
    s.documentView = _side;
    s.drawsBackground = NO;
    s.hasVerticalScroller = YES;
    s.autohidesScrollers = YES;
    return s;
}

- (Row *)rowFor:(Event *)e in:(Chat *)c {
    if (e.kind == ITEM_ASSISTANT) return [AssistantRow new];
    if (e.kind == ITEM_TOOL) {
        int number = e.number;
        __weak Chat *chat = c;
        if ([e.name isEqualToString:@"ask"]) {
            AskRow *q = [AskRow new];
            q.answer = ^(unsigned picked, NSString *other) { Chat *s = chat; if (s.agent) agent_choose(s.agent, number, picked, other.UTF8String); };
            q.skip = ^{ Chat *s = chat; if (s.agent) agent_answer(s.agent, number, false); };
            return q;
        }
        ToolRow *t = [ToolRow new];
        t.answer = ^(BOOL ok) { Chat *s = chat; if (s.agent) agent_answer(s.agent, number, ok); };
        return t;
    }
    Row *r = [Row new];
    if (e.kind == ITEM_NOTE || e.kind == ITEM_ERROR) {
        r.view = label(e.text, [NSFont systemFontOfSize:13], e.kind == ITEM_ERROR ? NSColor.systemRedColor : NSColor.secondaryLabelColor);
        return r;
    }
    NSStackView *in = column(8);
    for (NSArray *f in e.files) [in addArrangedSubview:fileView(f[0], f[1] == NSNull.null ? nil : f[1], 300)];
    if (e.text.length) [in addArrangedSubview:label(e.text, [NSFont systemFontOfSize:13.5], NSColor.labelColor)];
    NSBox *box = card(in, 12, 9);
    NSView *line = [NSView new];                 // full width, bubble on the right
    line.translatesAutoresizingMaskIntoConstraints = NO;
    [line addSubview:box];
    [NSLayoutConstraint activateConstraints:@[
        [box.trailingAnchor constraintEqualToAnchor:line.trailingAnchor], [box.topAnchor constraintEqualToAnchor:line.topAnchor],
        [box.bottomAnchor constraintEqualToAnchor:line.bottomAnchor], [box.widthAnchor constraintLessThanOrEqualToAnchor:line.widthAnchor multiplier:0.85]]];
    r.view = line;
    return r;
}

#pragma mark Sending

- (void)send:(id)sender {
    (void)sender;
    if (_chat.busy) { agent_stop(_chat.agent); return; }
    if (!_send.enabled) return;
    attachment files[ATTACH_MAX];
    size_t n = _files.count;
    for (size_t i = 0; i < n; i++) files[i] = _files[i]->file;
    [self applyOptions];
    char err[ERR_MAX] = "";
    if (!agent_send(_chat.agent, _input.string.UTF8String, files, n, err)) { [self fail:str(err)]; return; }
    for (Pending *p in _files) p->file = (attachment){0}; // the agent owns them now
    [_files removeAllObjects];
    _input.string = @"";
    [self fitInput];
    _chat.busy = YES;
    _working = _chat;
    _stick = YES;
    [self showFiles];
    [self readList];
    [self fail:@""];
    [self refresh];
}
// Not "stop:", which NSApplication answers first by ending the app.
- (void)stopAgent:(id)sender { (void)sender; if (_working) agent_stop(_working.agent); }
- (BOOL)textView:(NSTextView *)t doCommandBySelector:(SEL)s {
    if (t != _input || s != @selector(insertNewline:) || (NSApp.currentEvent.modifierFlags & NSEventModifierFlagShift)) return NO;
    if (!_chat.busy) [self send:nil];
    return YES;
}
- (void)textDidChange:(NSNotification *)n {
    if (n.object == _opening) [NSUserDefaults.standardUserDefaults setObject:_opening.string forKey:@"opening"];
    else [self fitInput];
    [self refresh];
}
// The message box grows with its text, up to a third of the window.
- (void)fitInput {
    [_input.layoutManager ensureLayoutForTextContainer:_input.textContainer];
    CGFloat text = ceil([_input.layoutManager usedRectForTextContainer:_input.textContainer].size.height) + 4;
    CGFloat h = MAX(56, MIN(text, _window.contentView.frame.size.height / 3));
    if (fabs(h - _inputHeight.constant) > 0.5) _inputHeight.constant = h;
}

#pragma mark Settings

- (think_level)level { return (think_level)MAX(THINK_OFF, MIN(THINK_HIGH, [NSUserDefaults.standardUserDefaults integerForKey:@"think"])); }
- (think_level)used { think_level own = _chat ? agent_harness(_chat.agent)->think : THINK_UNSET; return own == THINK_UNSET ? [self level] : own; } // the harness comes first
- (NSString *)opening { return _model.inject ? [NSUserDefaults.standardUserDefaults stringForKey:@"opening"] : @""; }
- (void)applyOptions {
    for (Chat *c in _working && _working != _chat ? @[_chat, _working] : _chat ? @[_chat] : @[])
        agent_set_options(c.agent, &(agent_options){.think = [self level], .opening = [self opening].UTF8String, .can_inject = _model.inject, .vision = _model.vision,
        .context = _model.context, .auto_edit = [NSUserDefaults.standardUserDefaults boolForKey:@"autoEdit"]});
}
- (NSString *)chosenHarness {
    NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
    NSString *id_ = [d stringForKey:@"harness"] ?: [d integerForKey:@"mode"] == 1 ? @"blender" : @"code"; // "mode": before harnesses
    return _known[id_] ? id_ : @"code";
}
- (void)readHarnesses {
    harness_entry *all;
    size_t n = harness_list(&all);
    NSMutableDictionary *known = [NSMutableDictionary new];
    [_harness removeAllItems];
    _harness.autoenablesItems = NO;
    for (size_t i = 0; i < n; i++) {
        NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:str(all[i].name) action:nil keyEquivalent:@""];
        item.representedObject = str(all[i].id);
        item.indentationLevel = all[i].depth;
        item.image = harnessIcon(all[i].problem ? @"exclamationmark.triangle" : str(all[i].icon), @"");
        item.toolTip = strOrNil(all[i].problem);
        item.enabled = !all[i].problem;
        [_harness.menu addItem:item];
        known[str(all[i].id)] = @[str(all[i].name), str(all[i].icon)];
    }
    harness_list_free(all, n);
    [_harness.menu addItem:NSMenuItem.separatorItem];
    [_harness addItemWithTitle:@"Edit Harnesses…"];
    _known = known;
    [self selectHarness];
}
- (void)selectHarness {
    NSString *id_ = _chat ? str(agent_harness(_chat.agent)->id) : [self chosenHarness];
    for (NSMenuItem *i in _harness.itemArray) if ([i.representedObject isEqual:id_]) [_harness selectItem:i];
}
// Only before the first message: the conversation belongs to its harness.
- (void)harnessChanged:(id)sender {
    (void)sender;
    NSString *id_ = _harness.selectedItem.representedObject;
    if (!id_) { [self selectHarness]; [self editHarnesses:nil]; return; }
    [NSUserDefaults.standardUserDefaults setObject:id_ forKey:@"harness"];
    [self takeHarness:id_];
}
- (void)takeHarness:(NSString *)id_ {
    char err[ERR_MAX] = "";
    if (_chat && !agent_set_harness(_chat.agent, id_.UTF8String, err)) { [self selectHarness]; [self fail:str(err)]; return; }
    [self checkHarness];
    [self refresh];
}
- (void)checkHarness {
    const harness *h = _chat ? agent_harness(_chat.agent) : NULL;
    [self fail:h && h->problem ? str(h->problem) : @""];
}
- (void)editHarnesses:(id)sender {
    (void)sender;
    if (!_harnesses) {
        _harnesses = [Harnesses new];
        __weak App *me = self;
        _harnesses.changed = ^{ [me harnessesChanged]; };
    }
    _harnesses.folder = _chat ? str(agent_root(_chat.agent)) : nil;
    [_harnesses show];
}
- (void)harnessesChanged {
    [self readHarnesses];
    if (_chat && !_chat.file && !_chat.rows.count) [self takeHarness:_known[str(agent_harness(_chat.agent)->id)] ? str(agent_harness(_chat.agent)->id) : [self chosenHarness]];
    [self selectHarness];
    [self showList];
}
- (void)autoEditChanged:(id)sender {
    (void)sender;
    [NSUserDefaults.standardUserDefaults setBool:_autoEdit.state == NSControlStateValueOn forKey:@"autoEdit"];
    [self applyOptions];
}
- (void)levelChanged:(id)sender {
    (void)sender;
    [NSUserDefaults.standardUserDefaults setInteger:_level.selectedSegment forKey:@"think"];
    [self refresh];
}
- (void)buildSettings {
    NSFont *small = [NSFont systemFontOfSize:11];
    _level = [NSSegmentedControl segmentedControlWithLabels:@[@"Off", @"Low", @"High"] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(levelChanged:)];
    _level.selectedSegment = [self level];
    _level.accessibilityLabel = @"Reasoning";
    _openingTitle = label(@"", [NSFont boldSystemFontOfSize:13], NSColor.labelColor);
    _openingNote = label(@"", small, NSColor.secondaryLabelColor);
    NSScrollView *box = [NSTextView scrollablePlainDocumentContentTextView];
    box.borderType = NSBezelBorder;
    [box.heightAnchor constraintEqualToConstant:96].active = YES;
    _opening = box.documentView;
    _opening.font = [NSFont systemFontOfSize:13];
    _opening.string = [NSUserDefaults.standardUserDefaults stringForKey:@"opening"];
    _opening.delegate = self;
    _opening.allowsUndo = YES;
    _opening.automaticQuoteSubstitutionEnabled = NO;
    _opening.automaticDashSubstitutionEnabled = NO;
    NSStackView *all = column(8);
    addWide(all, label(@"Reasoning", [NSFont boldSystemFontOfSize:13], NSColor.labelColor));
    [all addArrangedSubview:_level];
    _levelNote = label(@"", small, NSColor.secondaryLabelColor);
    addWide(all, _levelNote);
    [all setCustomSpacing:18 afterView:_levelNote];
    addWide(all, _openingTitle);
    addWide(all, box);
    addWide(all, _openingNote);
    [all setCustomSpacing:18 afterView:_openingNote];
    _autoEdit = [NSButton checkboxWithTitle:@"Change project files without asking" target:self action:@selector(autoEditChanged:)];
    _autoEdit.state = [NSUserDefaults.standardUserDefaults boolForKey:@"autoEdit"] ? NSControlStateValueOn : NSControlStateValueOff;
    [all addArrangedSubview:_autoEdit];
    addWide(all, label(@"Applies at once, only inside the project folder. Bash commands and files in .git always ask.", small, NSColor.secondaryLabelColor));
    for (NSView *v in all.arrangedSubviews)      // the panel sizes itself before its text has wrapped
        if ([v isKindOfClass:NSTextField.class]) ((NSTextField *)v).preferredMaxLayoutWidth = 348;
    NSViewController *c = [NSViewController new];
    c.view = [NSView new];
    [c.view addSubview:all];
    pin(all, c.view, 16, 16);
    [c.view.widthAnchor constraintEqualToConstant:380].active = YES;
    _settings = [NSPopover new];
    _settings.behavior = NSPopoverBehaviorTransient;
    _settings.contentViewController = c;
}
- (void)openSettings:(id)sender {
    (void)sender;
    if (_settings.shown) { [_settings close]; return; }
    if (!_settings) [self buildSettings];
    [self refresh];
    for (NSToolbarItem *i in _window.toolbar.items)
        if ([i.itemIdentifier isEqualToString:@"settings"]) [_settings showRelativeToToolbarItem:i];
}


- (void)chooseFiles:(id)sender {
    (void)sender;
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.allowsMultipleSelection = YES;
    if ([p runModal] == NSModalResponseOK) for (NSURL *u in p.URLs) [self load:u.path data:nil];
}
- (void)attachPasteboard:(NSPasteboard *)pb {
    [self fail:@""];
    NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[NSURL.class] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    for (NSURL *u in urls) [self load:u.path data:nil];
    if (urls.count) return;
    NSData *d = [pb dataForType:NSPasteboardTypePNG] ?: [pb dataForType:NSPasteboardTypeTIFF];
    if (d) [self load:@"image" data:d];
}
- (void)load:(NSString *)path data:(NSData *)data {
    if (!_model.online) { [self fail:@"Wait until the model is ready before attaching files."]; return; }
    BOOL vision = _model.vision;
    dispatch_async(_io, ^{
        Pending *p = [Pending new];
        char err[ERR_MAX] = "";
        BOOL ok = attach_load(path.fileSystemRepresentation, data.bytes, data.length, vision, &p->file, err);
        if (ok && p->file.kind == ATTACH_IMAGE) p.image = [[NSImage alloc] initWithData:[NSData dataWithBytes:p->file.data length:p->file.len]];
        NSString *why = str(err);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!ok) [self fail:why];
            else if (self->_files.count >= ATTACH_MAX) [self fail:[NSString stringWithFormat:@"At most %d attachments per message", ATTACH_MAX]];
            else { [self->_files addObject:p]; [self showFiles]; [self refresh]; }
        });
    });
}
- (void)showFiles {
    for (NSView *v in _fileRow.arrangedSubviews.copy) [v removeFromSuperview];
    for (Pending *p in _files) {
        NSButton *x = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"xmark.circle.fill" accessibilityDescription:@"Remove"] target:self action:@selector(dropFile:)];
        x.bordered = NO;
        x.tag = (NSInteger)[_files indexOfObjectIdenticalTo:p];
        x.accessibilityLabel = [@"Remove " stringByAppendingString:str(p->file.name)];
        NSStackView *one = [NSStackView stackViewWithViews:@[fileView(str(p->file.name), p.image, 72), x]];
        one.alignment = NSLayoutAttributeTop;
        one.spacing = 2;
        [_fileRow addArrangedSubview:one];
    }
    _fileRow.hidden = !_files.count;
}
- (void)dropFile:(NSButton *)b {
    if (b.tag < (NSInteger)_files.count) [_files removeObjectAtIndex:(NSUInteger)b.tag];
    [self showFiles];
    [self refresh];
}

#pragma mark Window

- (void)fail:(NSString *)s { _error.stringValue = s; _error.hidden = !s.length; }
#pragma mark What is going on

// Twice a second while something moves, every two seconds when idle, never while the window is hidden, once the model has answered.
- (void)sample {
    [self refreshBar];
    if (_sampleRunning || (_sampled && !(_window.occlusionState & NSWindowOcclusionStateVisible))) return;
    if (!_working && _live.phase <= LIVE_IDLE && ++_skipped < 4) return;
    _skipped = 0;
    _sampleRunning = YES;
    dispatch_async(_watch, ^{
        live_sample(&self->_sampling, self->_port);
        live_info l = self->_sampling;
        dispatch_async(dispatch_get_main_queue(), ^{ 
            BOOL other = strcmp(l.model, self->_live.model) != 0;
            self->_live = l; self->_sampleRunning = NO; self->_sampled = l.phase != LIVE_OFF;
            if (other) [self refresh];
            [self refreshBar];
        });
    });
}
- (void)refreshBar {
    if (!_bar) return;                           // the window resizes while it is being built
    BOOL waiting = NO, asking = NO;
    NSString *tool = nil;
    for (Row *r in _working.rows.allValues) {
        if (r.waiting) waiting = YES;
        if (r.asking) asking = YES;
        if (r.running) tool = r.running;
    }
    NSString *doing = [NSString stringWithFormat:@"%d %d %d %@", _working != nil, waiting, asking, tool];
    if (![doing isEqualToString:_doing]) { _doing = doing; _since = [NSDate date]; if (_side) [self showList]; }
    live_app a = {.busy = _working != nil, .waiting = waiting, .asking = asking, .starting = !_model.online && !_problem, .tool = tool.UTF8String, .seconds = -_since.timeIntervalSinceNow,
        .tokens = (_working ?: _chat).tokens};

    char text[256];
    live_tone tone = live_state(&_live, &a, text, sizeof text);
    _state.stringValue = str(text);
    _chat.tail.hidden = !_chat.busy || waiting || asking;
    _chat.doing.stringValue = str(text);
    _state.textColor = tone == TONE_IDLE || tone == TONE_OFF ? NSColor.secondaryLabelColor : NSColor.labelColor;
    _dot.textColor = tone == TONE_WAIT ? NSColor.systemOrangeColor : tone == TONE_IDLE ? NSColor.systemGreenColor : NSColor.tertiaryLabelColor;
    _dot.hidden = tone == TONE_WORK;
    _spin.hidden = tone != TONE_WORK;
    if (tone == TONE_WORK) [_spin startAnimation:nil]; else [_spin stopAnimation:nil];
    double part = live_progress(&_live);
    _read.hidden = part < 0;
    if (_read.indeterminate != (part == 0)) {     // no news from the engine yet: it moves, without a measure
        _read.indeterminate = part == 0;
        if (part == 0) [_read startAnimation:nil]; else [_read stopAnimation:nil];
    }
    _read.doubleValue = MAX(0, part);

    // As many numbers as fit beside the state, the most useful first.
    live_metric m[LIVE_METRICS];
    int n = live_metrics(&_live, &a, m);
    CGFloat room = _bar.frame.size.width - ceil(_state.attributedStringValue.size.width) - (part < 0 ? 100 : 190);
    NSString *shown = @"";
    for (int i = 0; i < n; i++) {
        NSString *longer = i ? [shown stringByAppendingFormat:@"   %@", str(m[i])] : str(m[i]);
        if ([longer sizeWithAttributes:@{NSFontAttributeName: _metrics.font}].width > room) break;
        shown = longer;
    }
    _metrics.stringValue = shown;

    if (!_details.superview.hidden) {
        char *d = live_details(&_live, &a), *log = _live.phase > LIVE_OFF ? server_log_tail(_logPath.fileSystemRepresentation, 5) : NULL;
        _details.stringValue = [[NSString stringWithFormat:@"%@%@%@", str(d), log && *log ? @"\nLast lines of ds4-server\n" : @"", str(log)]
            stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet];
        free(d);
        free(log);
    }
}
- (void)toggleDetails:(id)sender {
    (void)sender;
    BOOL show = _details.superview.hidden;
    _details.superview.hidden = !show;
    _more.state = show ? NSControlStateValueOn : NSControlStateValueOff;
    _more.image = [NSImage imageWithSystemSymbolName:show ? @"chevron.down" : @"chevron.up" accessibilityDescription:@"Engine Details"];
    [NSUserDefaults.standardUserDefaults setBool:show forKey:@"details"];
    [self refreshBar];
}
- (NSView *)buildBar {
    NSFont *small = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
    _spin = [NSProgressIndicator new];
    _spin.style = NSProgressIndicatorStyleSpinning;
    _spin.controlSize = NSControlSizeMini;
    _dot = oneLine(@"●", small, NSColor.tertiaryLabelColor);
    _state = oneLine(@"", small, NSColor.labelColor);
    [_state setContentCompressionResistancePriority:200 forOrientation:NSLayoutConstraintOrientationHorizontal];
    _read = [NSProgressIndicator new];
    _read.style = NSProgressIndicatorStyleBar;
    _read.controlSize = NSControlSizeSmall;
    _read.indeterminate = NO;
    _read.maxValue = 1;
    [_read.widthAnchor constraintEqualToConstant:80].active = YES;
    _metrics = oneLine(@"", small, NSColor.secondaryLabelColor);
    [_metrics setContentCompressionResistancePriority:100 forOrientation:NSLayoutConstraintOrientationHorizontal];
    _more = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"chevron.up" accessibilityDescription:@"Engine Details"] target:self action:@selector(toggleDetails:)];
    _more.bordered = NO;
    _more.toolTip = @"Engine Details";
    NSView *gap = [NSView new];
    [gap setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *line = [NSStackView stackViewWithViews:@[_spin, _dot, _state, _read, gap, _metrics, _more]];
    line.edgeInsets = NSEdgeInsetsMake(0, 14, 0, 12);
    [line.heightAnchor constraintEqualToConstant:26].active = YES;
    _details = label(@"", [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular], NSColor.secondaryLabelColor);
    NSStackView *box = column(0);                // hidden as one, margins included
    box.edgeInsets = NSEdgeInsetsMake(9, 14, 9, 14);
    [box addArrangedSubview:_details];
    [_details.widthAnchor constraintEqualToAnchor:box.widthAnchor constant:-28].active = YES;
    box.hidden = YES;
    NSBox *edge = [NSBox new];
    edge.boxType = NSBoxSeparator;
    NSStackView *all = column(0);
    addWide(all, edge);
    addWide(all, box);
    addWide(all, line);
    return _bar = all;
}

- (void)refresh {
    char file[256];
    live_model(&_live, file, sizeof file);
    NSString *name = *file ? str(file) : *_model.name ? str(_model.name) : @"Model ready"; // the family, when the file is unknown
    NSString *state = _model.online || _working ? [name stringByAppendingString:_model.vision ? @"  ·  sees images" : @"  ·  text only"] : _blocked ? @"Waiting for macOS: allow access to Documents" : @"Starting the model…";
    if (_problem) state = _problem;
    if (_model.online && !_problem)
        state = [state stringByAppendingFormat:@"  ·  reasoning %@%@", @[@"off", @"low", @"high"][[self used]], [self opening].length ? @" with opening" : @""];
    if (_settings) {
        BOOL can = _model.inject || !_model.online;
        const harness *own = _chat ? agent_harness(_chat.agent) : NULL;
        _levelNote.stringValue = own && own->think != THINK_UNSET ? [NSString stringWithFormat:@"Not used in this chat: %@ always has it %@. To change that: Chat > Harnesses…", str(own->name), @[@"off", @"low", @"high"][own->think]]
            : @"For the harnesses that do not choose their own. Applies from the next message. Changing it during a chat makes the model read the whole conversation again, once.";
        _openingTitle.stringValue = [self used] == THINK_OFF ? @"Opening of the reply" : @"Opening of the reasoning";
        _openingNote.stringValue = can ? @"The model goes on from this text as if it had written it. Applies to the first reply to each message, not after tools. Empty: the model decides."
            : @"The running ds4-server cannot do this. Quit it and reopen ds4-gui, which starts its own.";
        _opening.editable = can;
        _opening.textColor = can ? NSColor.labelColor : NSColor.disabledControlTextColor;
    }
    const harness *h = _chat ? agent_harness(_chat.agent) : NULL;
    _empty.stringValue = h ? str(h->welcome) : @"";
    if (h && _model.online && !_problem) state = [NSString stringWithFormat:@"%@  ·  %@", str(h->name), state];
    if (![_window.subtitle isEqualToString:state]) _window.subtitle = state;

    BOOL text = [_input.string stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].length > 0;
    BOOL elsewhere = _working && _working != _chat;
    _hint.stringValue = elsewhere ? @"Another chat is working: one at a time" : @"Return to send, Shift+Return for a new line";
    _send.title = _chat.busy ? @"Stop" : @"Send";
    _send.bezelColor = _chat.busy ? NSColor.systemRedColor : NSColor.controlAccentColor;
    _send.enabled = _chat.busy || (_chat && !elsewhere && _model.online && (text || _files.count));
    [self refreshBar];
}
- (void)windowDidChangeOcclusionState:(NSNotification *)n { (void)n; _skipped = 4; [self sample]; } // back in view: catch up at once
- (void)windowDidResize:(NSNotification *)n { (void)n; [self fitInput]; [self refreshBar]; }
- (void)logResized { if (_stick) [self scrollDown]; }
- (void)scrollDown {
    NSClipView *c = _scroll.contentView;
    CGFloat y = MAX(0, _scroll.documentView.frame.size.height - c.bounds.size.height);
    [c scrollToPoint:NSMakePoint(0, y)];
    [_scroll reflectScrolledClipView:c];
}
- (void)scrolled { NSClipView *c = _scroll.contentView; _stick = NSMaxY(c.bounds) >= _scroll.documentView.frame.size.height - 40; }

// All of a small window, at least 780 when there is room, then 70% of it: lines stay readable in full screen.
- (void)spread:(NSView *)v in:(NSView *)all {
    NSLayoutConstraint *share = [v.widthAnchor constraintEqualToAnchor:all.widthAnchor multiplier:0.7], *least = [v.widthAnchor constraintGreaterThanOrEqualToConstant:780];
    share.priority = 400;                        // below 500, or they would resize the window
    least.priority = 450;
    [NSLayoutConstraint activateConstraints:@[share, least, [v.widthAnchor constraintLessThanOrEqualToAnchor:all.widthAnchor constant:-40], [v.widthAnchor constraintLessThanOrEqualToConstant:1300]]];
}
- (void)buildWindow {
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1080, 720)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView
        backing:NSBackingStoreBuffered defer:NO];
    _window.releasedWhenClosed = NO;
    _window.minSize = NSMakeSize(460, 380);
    _window.title = @"ds4-gui";
    _window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    _window.delegate = self;
    _window.tabbingMode = NSWindowTabbingModeDisallowed;
    NSToolbar *bar = [[NSToolbar alloc] initWithIdentifier:@"main"];
    bar.delegate = self;
    bar.displayMode = NSToolbarDisplayModeIconOnly;
    _window.toolbar = bar;
    DropView *root = _root = [DropView new];
    root.target = self;
    [root registerForDraggedTypes:@[NSPasteboardTypeFileURL, NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
    NSViewController *left = [NSViewController new], *right = [NSViewController new];
    left.view = [self buildSide];
    right.view = root;
    _split = [NSSplitViewController new];
    NSSplitViewItem *side = [NSSplitViewItem sidebarWithViewController:left], *main = [NSSplitViewItem splitViewItemWithViewController:right];
    side.minimumThickness = 180;
    side.maximumThickness = 360;
    side.holdingPriority = 480;                  // above the wishes of the transcript for its width
    main.minimumThickness = 460;
    [_split addSplitViewItem:side];
    [_split addSplitViewItem:main];
    _split.minimumThicknessForInlineSidebars = 700; // in a narrower window the list folds away
    BOOL first = ![NSUserDefaults.standardUserDefaults objectForKey:@"NSSplitView Subview Frames chats"];
    _split.splitView.autosaveName = @"chats";

    // Transcript
    Flipped *doc = [Flipped new];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    _scroll = [NSScrollView new];
    _scroll.translatesAutoresizingMaskIntoConstraints = NO;
    _scroll.hasVerticalScroller = YES;
    _scroll.drawsBackground = NO;
    _scroll.documentView = doc;
    _empty = label(@"", [NSFont systemFontOfSize:15], NSColor.secondaryLabelColor);
    _empty.alignment = NSTextAlignmentCenter;
    _harness = [NSPopUpButton new];
    _harness.target = self;
    _harness.action = @selector(harnessChanged:);
    _harness.controlSize = NSControlSizeLarge;
    _harness.accessibilityLabel = @"Harness";
    [self readHarnesses];
    _start = column(16);
    _start.alignment = NSLayoutAttributeCenterX;
    _start.translatesAutoresizingMaskIntoConstraints = NO;
    [_start addArrangedSubview:_harness];
    [_start addArrangedSubview:_empty];

    // Message box
    _input = [[Composer alloc] initWithFrame:NSMakeRect(0, 0, 600, 56)];
    _input.target = self;
    _input.delegate = self;
    _input.richText = NO;
    _input.font = [NSFont systemFontOfSize:14];
    _input.drawsBackground = NO;
    _input.allowsUndo = YES;
    _input.verticallyResizable = YES;
    _input.autoresizingMask = NSViewWidthSizable;
    _input.automaticQuoteSubstitutionEnabled = NO; // this is where code gets pasted
    _input.automaticDashSubstitutionEnabled = NO;
    _input.automaticTextReplacementEnabled = NO;
    _input.accessibilityLabel = @"Message";
    NSScrollView *box = [NSScrollView new];
    box.documentView = _input;
    box.drawsBackground = NO;
    box.hasVerticalScroller = YES;
    box.autohidesScrollers = YES;
    _inputHeight = [box.heightAnchor constraintEqualToConstant:56];
    _inputHeight.active = YES;
    _fileRow = [NSStackView new];
    _fileRow.spacing = 10;
    _fileRow.hidden = YES;
    _attach = [NSButton buttonWithTitle:@"Attach" target:self action:@selector(chooseFiles:)];
    _send = [NSButton buttonWithTitle:@"Send" target:self action:@selector(send:)];
    NSTextField *hint = _hint = oneLine(@"", [NSFont systemFontOfSize:11], NSColor.tertiaryLabelColor);
    [hint setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [hint setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *buttons = [NSStackView stackViewWithViews:@[_attach, hint, _send]];
    NSStackView *inside = column(8);
    [inside addArrangedSubview:_fileRow];
    addWide(inside, box);
    addWide(inside, buttons);
    _error = label(@"", [NSFont systemFontOfSize:12], NSColor.systemRedColor);
    _error.hidden = YES;
    _folder = label(@"", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor); // the whole path, on more lines if needed
    _folder.lineBreakMode = NSLineBreakByCharWrapping;
    _folder.accessibilityLabel = @"Project folder";
    NSStackView *bottom = column(7);
    addWide(bottom, _error);
    addWide(bottom, _folder);
    addWide(bottom, card(inside, 10, 10));

    NSView *live = [self buildBar];
    for (NSView *v in @[_scroll, _start, bottom, live]) [root addSubview:v];
    [self spread:bottom in:root];
    NSLayoutGuide *safe = root.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [bottom.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
        [doc.widthAnchor constraintEqualToAnchor:_scroll.contentView.widthAnchor],
        [doc.topAnchor constraintEqualToAnchor:_scroll.contentView.topAnchor], [doc.leadingAnchor constraintEqualToAnchor:_scroll.contentView.leadingAnchor],
        [_scroll.topAnchor constraintEqualToAnchor:safe.topAnchor], [_scroll.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [_scroll.trailingAnchor constraintEqualToAnchor:root.trailingAnchor], [_scroll.bottomAnchor constraintEqualToAnchor:bottom.topAnchor constant:-8],
        [bottom.bottomAnchor constraintEqualToAnchor:live.topAnchor constant:-12], [live.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [live.leadingAnchor constraintEqualToAnchor:root.leadingAnchor], [live.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [_start.centerXAnchor constraintEqualToAnchor:_scroll.centerXAnchor], [_start.centerYAnchor constraintEqualToAnchor:_scroll.centerYAnchor],
        [_start.widthAnchor constraintLessThanOrEqualToAnchor:_scroll.widthAnchor constant:-40]]];

    doc.postsFrameChangedNotifications = YES;
    _scroll.contentView.postsFrameChangedNotifications = YES;
    NSNotificationCenter *c = NSNotificationCenter.defaultCenter;
    [c addObserver:self selector:@selector(logResized) name:NSViewFrameDidChangeNotification object:doc];
    [c addObserver:self selector:@selector(logResized) name:NSViewFrameDidChangeNotification object:_scroll.contentView];
    [c addObserver:self selector:@selector(scrolled) name:NSScrollViewDidLiveScrollNotification object:_scroll];
    if ([NSUserDefaults.standardUserDefaults boolForKey:@"details"]) [self toggleDetails:nil];
    _window.contentViewController = _split;
    [_window setContentSize:NSMakeSize(1080, 720)];
    if (first) [_split.splitView setPosition:240 ofDividerAtIndex:0];
    [self readList];
    [_window center];
    _window.frameAutosaveName = @"main";
    [_window makeKeyAndOrderFront:nil];
    [_window makeFirstResponder:_input];
}

- (NSArray *)toolbarDefaultItemIdentifiers:(NSToolbar *)t { (void)t; return @[NSToolbarToggleSidebarItemIdentifier, NSToolbarSidebarTrackingSeparatorItemIdentifier, NSToolbarFlexibleSpaceItemIdentifier, @"settings", @"folder", @"new"]; }
- (NSArray *)toolbarAllowedItemIdentifiers:(NSToolbar *)t { return [self toolbarDefaultItemIdentifiers:t]; }
- (NSToolbarItem *)toolbar:(NSToolbar *)t itemForItemIdentifier:(NSString *)i willBeInsertedIntoToolbar:(BOOL)f {
    (void)t; (void)f;
    BOOL folder = [i isEqualToString:@"folder"], settings = [i isEqualToString:@"settings"];
    NSToolbarItem *item = [[NSToolbarItem alloc] initWithItemIdentifier:i];
    item.label = item.toolTip = settings ? @"Settings" : folder ? @"Open project" : @"New chat";
    item.image = [NSImage imageWithSystemSymbolName:settings ? @"slider.horizontal.3" : folder ? @"folder" : @"square.and.pencil" accessibilityDescription:item.label];
    item.target = self;
    item.action = settings ? @selector(openSettings:) : folder ? @selector(chooseFolder:) : @selector(newChat:);
    item.bordered = YES;
    return item;
}
- (BOOL)validateToolbarItem:(NSToolbarItem *)i {
    return ![i.itemIdentifier isEqualToString:@"new"] || _chat.rows.count;
}
- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if (i.action == @selector(toggleDetails:)) i.state = _details.superview.hidden ? NSControlStateValueOff : NSControlStateValueOn;
    if (i.action == @selector(stopAgent:)) return _working != nil;
    if (i.action == @selector(newChat:)) return _chat.rows.count;
    if (i.action == @selector(deleteChat:)) return [self clicked] && ![[self clicked].file isEqualToString:_working.file];
    if (i.action == @selector(chooseModel:)) return !_working;
    if (i.action == @selector(restartServer:)) return !_model.online && !_working;
    return YES;
}

- (void)buildMenu {
    NSMenu *main = [NSMenu new];
    NSMenu * (^menu)(NSString *) = ^(NSString *title) {
        NSMenuItem *i = [main addItemWithTitle:title action:nil keyEquivalent:@""];
        i.submenu = [[NSMenu alloc] initWithTitle:title];
        return i.submenu;
    };
    NSMenu *app = menu(@"ds4-gui"), *chat = menu(@"Chat"), *edit = menu(@"Edit"), *model = menu(@"Model"), *view = menu(@"View"), *win = menu(@"Window");
    [app addItemWithTitle:@"Hide ds4-gui" action:@selector(hide:) keyEquivalent:@"h"];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Quit ds4-gui" action:@selector(terminate:) keyEquivalent:@"q"];
    [chat addItemWithTitle:@"Open Project…" action:@selector(chooseFolder:) keyEquivalent:@"o"];
    [chat addItemWithTitle:@"New Chat" action:@selector(newChat:) keyEquivalent:@"n"];
    [chat addItemWithTitle:@"Attach Files…" action:@selector(chooseFiles:) keyEquivalent:@"A"];
    [chat addItemWithTitle:@"Stop" action:@selector(stopAgent:) keyEquivalent:@"."];
    [chat addItem:NSMenuItem.separatorItem];
    [chat addItemWithTitle:@"Harnesses…" action:@selector(editHarnesses:) keyEquivalent:@"H"];
    [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
    [edit addItem:NSMenuItem.separatorItem];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [model addItemWithTitle:@"Settings…" action:@selector(openSettings:) keyEquivalent:@","];
    [model addItemWithTitle:@"Start ds4-server" action:@selector(restartServer:) keyEquivalent:@""];
    [model addItemWithTitle:@"ds4 Folder…" action:@selector(chooseServer:) keyEquivalent:@""];
    model.delegate = self;                       // lists the models each time it opens
    [view addItemWithTitle:@"Show or Hide Chats" action:@selector(toggleSidebar:) keyEquivalent:@"s"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    [view addItemWithTitle:@"Engine Details" action:@selector(toggleDetails:) keyEquivalent:@"d"];
    [view addItemWithTitle:@"Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    [win addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [win addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    NSApp.windowsMenu = win;
    NSApp.mainMenu = main;
}
@end

int main(void) {
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        static App *delegate;
        delegate = [App new];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
