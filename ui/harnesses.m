// The Harnesses window. Included by main.m. What a harness is and what a change
// does to it is decided in core/harness.c: here it is only shown.

static NSButton *check(NSString *title, BOOL on) {
    NSButton *b = [NSButton checkboxWithTitle:title target:nil action:nil];
    b.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    return b;
}
static NSTextField *field(NSString *s, NSString *hint, NSView *in, CGFloat y, CGFloat h) {
    NSTextField *f = [[NSTextField alloc] initWithFrame:NSMakeRect(0, y, 440, h)];
    f.stringValue = s;
    f.placeholderString = hint;
    [in addSubview:f];
    return f;
}
static void caption(NSString *s, NSView *in, CGFloat y) {
    NSTextField *l = oneLine(s, [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor);
    l.frame = NSMakeRect(0, y, 440, 15);
    [in addSubview:l];
}
static NSArray<NSString *> *linesOf(NSString *s) {
    NSMutableArray *out = [NSMutableArray new];
    for (NSString *l in [s componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) if (l.length) [out addObject:l];
    return out;
}

// The form of an MCP server: its command, then the tools to take from it.
@interface ServerForm : NSObject
@property NSView *view;
@property NSString *folder, *home;                // the project, the harness
- (instancetype)initWith:(const harness_server *)s;
- (NSArray<NSString *> *)picked;
@end
@implementation ServerForm { @public NSTextField *_command, *_note; NSButton *_connect, *_ask, *_pictures; NSProgressIndicator *_spin; NSStackView *_list; NSMutableArray<NSButton *> *_tools; atomic_bool _stop; }
- (instancetype)initWith:(const harness_server *)s {
    self = [super init];
    _tools = [NSMutableArray new];
    self.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 440, 330)];
    caption(@"Command that starts the server", self.view, 312);
    _command = field(s ? str(s->command) : @"", @"npx -y @playwright/mcp@latest --headless", self.view, 286, 22);
    _connect = [NSButton buttonWithTitle:@"List Its Tools" target:self action:@selector(connect:)];
    _connect.frame = NSMakeRect(-6, 250, 130, 30);
    [self.view addSubview:_connect];
    _spin = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(130, 257, 16, 16)];
    _spin.style = NSProgressIndicatorStyleSpinning;
    _spin.displayedWhenStopped = NO;
    [self.view addSubview:_spin];
    _note = oneLine(@"", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor);
    _note.frame = NSMakeRect(152, 257, 288, 15);
    [self.view addSubview:_note];
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 58, 440, 186)];
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;
    Flipped *doc = [Flipped new];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    _list = column(5);
    [doc addSubview:_list];
    pin(_list, doc, 8, 8);
    scroll.documentView = doc;
    [doc.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor].active = YES;
    [self.view addSubview:scroll];
    _ask = check(@"Ask me before each use", !s || s->ask);
    _ask.frame = NSMakeRect(0, 28, 440, 18);
    [self.view addSubview:_ask];
    _pictures = check(@"Give it the last picture I attached", s && s->pictures);
    _pictures.frame = NSMakeRect(0, 6, 440, 18);
    [self.view addSubview:_pictures];
    for (size_t i = 0; s && i < s->tool_count; i++) [self add:str(s->tools[i]) about:@"" on:YES];
    if (!s) _note.stringValue = @"Take only the tools you need: each one slows the model down.";
    return self;
}
- (void)add:(NSString *)name about:(NSString *)about on:(BOOL)on {
    NSButton *b = check(name, on);
    b.toolTip = about;
    [_tools addObject:b];
    [_list addArrangedSubview:b];
    if (about.length) addWide(_list, oneLine([@"      " stringByAppendingString:about], [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor));
}
- (NSArray<NSString *> *)picked {
    NSMutableArray *out = [NSMutableArray new];
    for (NSButton *b in _tools) if (b.state == NSControlStateValueOn) [out addObject:b.title];
    return out;
}
- (void)connect:(id)sender {
    (void)sender;
    NSString *command = _command.stringValue, *folder = self.folder, *home = self.home;
    if (!command.length) return;
    _connect.enabled = NO;
    _note.stringValue = @"Starting it: the first time it may download…";
    [_spin startAnimation:nil];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        buf b = {0};
        char err[ERR_MAX] = "";
        bool ok = harness_ask_server(command.UTF8String, home.fileSystemRepresentation, folder.fileSystemRepresentation, &self->_stop, &b, err);
        NSString *found = str(buf_str(&b)), *why = str(err);
        buf_free(&b);
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ // also while a sheet is open
            [self->_spin stopAnimation:nil];
            self->_connect.enabled = YES;
            self->_note.stringValue = ok ? @"Choose the ones to use." : why;
            self->_note.toolTip = self->_note.stringValue;
            if (!ok) return;
            NSArray *was = [self picked];
            for (NSView *v in self->_list.arrangedSubviews.copy) [v removeFromSuperview];
            [self->_tools removeAllObjects];
            for (NSString *l in linesOf(found)) {
                NSRange tab = [l rangeOfString:@"\t"];
                NSString *name = [l substringToIndex:tab.location];
                [self add:name about:[l substringFromIndex:tab.location + 1] on:[was containsObject:name]];
            }
        });
        CFRunLoopWakeUp(CFRunLoopGetMain());
    });
}
- (void)end { atomic_store(&_stop, true); }
@end

@interface Harnesses : NSObject <NSWindowDelegate, NSTableViewDataSource, NSTableViewDelegate, NSTextViewDelegate, NSTextFieldDelegate>
@property(copy) void (^changed)(void);           // something was saved
@property NSString *folder;                      // where to try an MCP server
@end
@implementation Harnesses {
    NSWindow *_window; NSTableView *_table; harness_entry *_all; size_t _count; harness_file *_file; BOOL _filling, _dirty;
    NSTextField *_name, *_origin, *_error, *_inheritedTitle; NSPopUpButton *_extends, *_reasoning; NSButton *_own, *_showInherited; NSTextView *_prompt; CodeView *_inherited; NSStackView *_page, *_tools, *_adds;
}
- (void)show {
    if (!_window) [self build];
    [self reload:_file ? str(_file->id) : nil];
    [_window makeKeyAndOrderFront:nil];
}
- (void)build {
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 900, 660) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered defer:YES];
    _window.title = @"Harnesses";
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.contentMinSize = NSMakeSize(720, 420);
    _table = [NSTableView new];
    [_table addTableColumn:[[NSTableColumn alloc] initWithIdentifier:@"h"]];
    _table.headerView = nil;
    _table.rowHeight = 26;
    _table.style = NSTableViewStyleSourceList;
    _table.dataSource = self;
    _table.delegate = self;
    _table.accessibilityLabel = @"Harnesses";
    NSScrollView *left = [NSScrollView new];
    left.documentView = _table;
    left.hasVerticalScroller = YES;
    left.drawsBackground = NO;

    _name = [NSTextField textFieldWithString:@""];
    _name.font = [NSFont boldSystemFontOfSize:15];
    _name.delegate = self;
    _name.accessibilityLabel = @"Name";
    _extends = [NSPopUpButton new];
    _extends.target = self;
    _extends.action = @selector(extendsChanged:);
    _extends.accessibilityLabel = @"Extends";
    _reasoning = [NSPopUpButton new];
    [_reasoning addItemsWithTitles:@[@"", @"Off", @"Low", @"High"]];
    _reasoning.target = self;
    _reasoning.action = @selector(reasoningChanged:);
    _reasoning.accessibilityLabel = @"Reasoning";
    _origin = label(@"", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor);
    _own = [NSButton buttonWithTitle:@"" target:self action:@selector(own:)];
    NSStackView *buttons = [NSStackView stackViewWithViews:@[[NSButton buttonWithTitle:@"New From This…" target:self action:@selector(create:)], _own, [NSButton buttonWithTitle:@"Show in Finder" target:self action:@selector(reveal:)]]];
    _error = label(@"", [NSFont systemFontOfSize:12], NSColor.systemRedColor);
    _showInherited = [NSButton buttonWithTitle:@"" target:self action:@selector(toggleInherited:)];
    _showInherited.bezelStyle = NSBezelStyleDisclosure;
    _showInherited.buttonType = NSButtonTypePushOnPushOff;
    _showInherited.accessibilityLabel = @"Show the inherited instructions";
    _inheritedTitle = oneLine(@"", [NSFont systemFontOfSize:12], NSColor.secondaryLabelColor);
    _inherited = [[CodeView alloc] initWithTint:nil];
    _inherited.hidden = YES;
    NSScrollView *box = [NSTextView scrollablePlainDocumentContentTextView];
    box.borderType = NSBezelBorder;
    [box.heightAnchor constraintEqualToConstant:170].active = YES;
    _prompt = box.documentView;
    _prompt.font = [NSFont systemFontOfSize:13];
    _prompt.delegate = self;
    _prompt.allowsUndo = YES;
    _prompt.automaticQuoteSubstitutionEnabled = NO;
    _prompt.automaticDashSubstitutionEnabled = NO;
    _prompt.accessibilityLabel = @"Instructions";
    _tools = column(7);
    _adds = [NSStackView stackViewWithViews:@[[NSButton buttonWithTitle:@"Add Command…" target:self action:@selector(addCommand:)], [NSButton buttonWithTitle:@"Add MCP Server…" target:self action:@selector(addServer:)]]];
    NSFont *bold = [NSFont boldSystemFontOfSize:13];
    _page = column(9);
    addWide(_page, _name);
    [_page addArrangedSubview:[NSStackView stackViewWithViews:@[oneLine(@"Extends", [NSFont systemFontOfSize:13], NSColor.labelColor), _extends, oneLine(@"Reasoning", [NSFont systemFontOfSize:13], NSColor.labelColor), _reasoning]]];
    addWide(_page, _origin);
    [_page addArrangedSubview:buttons];
    addWide(_page, _error);
    [_page setCustomSpacing:20 afterView:_error];
    addWide(_page, label(@"Instructions", bold, NSColor.labelColor));
    [_page addArrangedSubview:[NSStackView stackViewWithViews:@[_showInherited, _inheritedTitle]]];
    addWide(_page, _inherited);
    addWide(_page, box);
    addWide(_page, label(@"{folder} becomes the project folder. Keep it short: the model reads it in every chat.", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor));
    [_page setCustomSpacing:20 afterView:_page.arrangedSubviews.lastObject];
    addWide(_page, label(@"Tools", bold, NSColor.labelColor));
    addWide(_page, _tools);
    [_page addArrangedSubview:_adds];
    addWide(_page, label(@"Changes are saved as you make them and apply to new chats.", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor));

    Flipped *doc = [Flipped new];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    [doc addSubview:_page];
    pin(_page, doc, 22, 20);
    NSScrollView *right = [NSScrollView new];
    right.hasVerticalScroller = YES;
    right.drawsBackground = NO;
    right.documentView = doc;
    NSView *root = [NSView new];
    NSBox *line = [NSBox new];
    line.boxType = NSBoxCustom;                  // a separator would want to be 1 point tall
    line.borderWidth = 0;
    line.fillColor = NSColor.separatorColor;
    for (NSView *v in @[left, right, line]) { v.translatesAutoresizingMaskIntoConstraints = NO; [root addSubview:v]; }
    [NSLayoutConstraint activateConstraints:@[
        [left.leadingAnchor constraintEqualToAnchor:root.leadingAnchor], [left.topAnchor constraintEqualToAnchor:root.topAnchor], [left.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [left.widthAnchor constraintEqualToConstant:230], [line.leadingAnchor constraintEqualToAnchor:left.trailingAnchor], [line.widthAnchor constraintEqualToConstant:1],
        [line.topAnchor constraintEqualToAnchor:root.topAnchor], [line.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [right.leadingAnchor constraintEqualToAnchor:line.trailingAnchor], [right.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [right.topAnchor constraintEqualToAnchor:root.topAnchor], [right.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [doc.widthAnchor constraintEqualToAnchor:right.contentView.widthAnchor], [doc.topAnchor constraintEqualToAnchor:right.contentView.topAnchor], [doc.leadingAnchor constraintEqualToAnchor:right.contentView.leadingAnchor]]];
    _window.contentView = root;
    [_window setContentSize:NSMakeSize(900, 660)];
    [_window center];
    _window.frameAutosaveName = @"harnesses";
}

#pragma mark The list

- (void)reload:(NSString *)wanted {
    _filling = YES;
    harness_list_free(_all, _count);
    _count = harness_list(&_all);
    [_table reloadData];
    NSUInteger at = 0;
    for (size_t i = 0; i < _count; i++) if ([str(_all[i].id) isEqualToString:wanted]) at = i;
    if (_count) [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:at] byExtendingSelection:NO];
    _filling = NO;
    [self open];
}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { (void)t; return (NSInteger)_count; }
- (NSView *)tableView:(NSTableView *)t viewForTableColumn:(NSTableColumn *)c row:(NSInteger)r {
    (void)t; (void)c;
    const harness_entry *e = &_all[r];
    NSTableCellView *cell = [NSTableCellView new];
    NSImageView *icon = [NSImageView imageViewWithImage:harnessIcon(e->problem ? @"exclamationmark.triangle" : str(e->icon), @"")];
    [icon.widthAnchor constraintEqualToConstant:22].active = YES;
    NSTextField *name = oneLine(str(e->name), [NSFont systemFontOfSize:13], NSColor.labelColor);
    name.toolTip = strOrNil(e->problem);
    cell.textField = name;
    NSStackView *line = [NSStackView stackViewWithViews:@[icon, name]];
    line.spacing = 5;
    [cell addSubview:line];
    line.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[[line.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:e->depth * 16], [line.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
        [line.trailingAnchor constraintLessThanOrEqualToAnchor:cell.trailingAnchor]]];
    return cell;
}
- (void)tableViewSelectionDidChange:(NSNotification *)n { (void)n; if (!_filling) { [self flush]; [self open]; } }
- (const harness_entry *)entry { NSInteger r = _table.selectedRow; return r >= 0 && (size_t)r < _count ? &_all[r] : NULL; }

#pragma mark One harness

- (void)open {
    char err[ERR_MAX] = "";
    const harness_entry *e = [self entry];
    harness_file_free(_file);
    _file = e ? harness_read(e->id, err) : NULL;
    [self fill:str(err)];
}
- (void)fill:(NSString *)problem {
    const harness_entry *e = [self entry];
    BOOL mine = _file && _file->mine, custom = e && e->shipped && e->mine;
    harness *h = _file ? harness_preview(_file) : NULL;
    _filling = YES;
    _dirty = NO;
    _name.stringValue = _file ? str(_file->name) : e ? str(e->id) : @"";
    _name.editable = _name.bezeled = _name.drawsBackground = mine;
    _prompt.string = _file ? str(_file->prompt) : @"";
    _prompt.editable = mine;
    _prompt.textColor = mine ? NSColor.labelColor : NSColor.secondaryLabelColor;
    [_extends removeAllItems];
    BOOL self_ = _file && _file->extends && !strcmp(_file->extends, _file->id);
    if (self_) [_extends addItemWithTitle:[@"the original " stringByAppendingString:str(_file->name)]];
    else {
        [_extends addItemWithTitle:@"Nothing"];
        for (size_t i = 0; i < _count; i++) if (_file && strcmp(_all[i].id, _file->id)) {
            NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:str(_all[i].name) action:nil keyEquivalent:@""];
            item.representedObject = str(_all[i].id);
            [_extends.menu addItem:item];
            if (_file->extends && !strcmp(_all[i].id, _file->extends)) [_extends selectItem:item];
        }
    }
    _extends.enabled = mine && !self_;
    NSArray *levels = @[@"off", @"low", @"high"];
    harness *base = _file ? harness_preview(&(harness_file){.id = _file->id, .name = _file->name, .extends = _file->extends, .prompt = "", .folder = _file->folder}) : NULL; // without its own choice
    [_reasoning itemAtIndex:0].title = base && base->think != THINK_UNSET ? [NSString stringWithFormat:@"Inherited (%@)", levels[base->think]] : @"As in Settings";
    harness_free(base);
    NSUInteger level = _file && _file->reasoning ? [levels indexOfObject:str(_file->reasoning)] : NSNotFound;
    [_reasoning selectItemAtIndex:level == NSNotFound ? 0 : (NSInteger)level + 1];
    _reasoning.enabled = mine;
    _origin.stringValue = custom ? @"Your version of a harness that comes with the app. The ones that extend it follow your changes." : mine ? @"Yours." : @"Comes with the app. To change it, customize it or make a new one from it.";
    _own.title = custom ? @"Restore Original" : mine || (e && !e->shipped) ? @"Move to Trash" : @"Customize";
    _error.stringValue = problem.length ? problem : h && h->problem ? str(h->problem) : @"";
    _error.hidden = !_error.stringValue.length;
    BOOL some = h && *h->inherited;
    _showInherited.superview.hidden = !some;
    _inheritedTitle.stringValue = some ? [NSString stringWithFormat:@"Inherited from %@, before these", _extends.titleOfSelectedItem] : @"";
    _inherited.code = h ? str(h->inherited) : @"";
    _inherited.hidden = !some || _showInherited.state != NSControlStateValueOn;
    _adds.hidden = !mine;
    for (NSView *v in _tools.arrangedSubviews.copy) [v removeFromSuperview];
    if (h) [self fillTools:h mine:mine];
    harness_free(h);
    _filling = NO;
}
- (void)row:(NSString *)name about:(NSString *)about from:(NSString *)from on:(BOOL)on own:(tool_kind)kind mine:(BOOL)mine {
    NSButton *b = check(name, on);
    b.target = self;
    b.action = @selector(toolChanged:);
    b.enabled = mine && kind == TOOL_NATIVE;     // one's own commands are changed or removed, not switched off
    NSTextField *d = oneLine(linesOf(about).firstObject ?: @"", [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor), *f = oneLine(from, [NSFont systemFontOfSize:11], NSColor.tertiaryLabelColor);
    d.toolTip = about;
    [d setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [d setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *line = [NSStackView stackViewWithViews:@[b, d, f]];
    if (mine && kind != TOOL_NATIVE) {
        NSButton *edit = [NSButton buttonWithTitle:@"Edit…" target:self action:kind == TOOL_COMMAND ? @selector(editCommand:) : @selector(editServer:)];
        edit.controlSize = NSControlSizeSmall;
        edit.identifier = name;
        [line addArrangedSubview:edit];
    }
    addWide(_tools, line);
}
- (void)fillTools:(harness *)h mine:(BOOL)mine {
    NSMutableSet *shown = [NSMutableSet new];
    for (size_t i = 0; i < h->tool_count; i++) {
        const harness_tool *t = &h->tools[i];
        BOOL here = NO;
        for (size_t k = 0; k < _file->command_count; k++) here |= t->kind == TOOL_COMMAND && !strcmp(_file->commands[k].name, t->name);
        for (size_t k = 0; k < _file->server_count; k++) here |= t->kind == TOOL_SERVER && !strcmp(_file->servers[k].command, t->command);
        NSString *about = t->kind == TOOL_SERVER ? [@"MCP: " stringByAppendingString:str(t->command)] : *t->description ? str(t->description) : str(t->command);
        NSString *from = strcmp(t->from, _file->name) ? [@"from " stringByAppendingString:str(t->from)] : @"";
        if (t->ask && !(t->kind == TOOL_NATIVE && [@[@"write", @"edit"] containsObject:str(t->name)])) from = [from stringByAppendingString:from.length ? @"  ·  asks you" : @"asks you"];
        [self row:str(t->name) about:about from:from on:YES own:here ? t->kind : TOOL_NATIVE mine:mine];
        [shown addObject:str(t->name)];
    }
    if (!mine) return;
    for (size_t i = 0; i < _file->without_count; i++) if (![shown containsObject:str(_file->without[i])]) {
        [self row:str(_file->without[i]) about:@"" from:@"inherited, switched off" on:NO own:TOOL_NATIVE mine:YES];
        [shown addObject:str(_file->without[i])];
    }
    const char *name, *about, *text;
    bool ask;
    for (size_t i = 0; (name = tool_native_name(i)); i++) if (![shown containsObject:str(name)] && tool_native(name, &about, &text, &ask))
        [self row:str(name) about:[str(about) componentsSeparatedByString:@"\""].firstObject from:@"" on:NO own:TOOL_NATIVE mine:YES];
}

#pragma mark Changes

- (BOOL)save {
    char err[ERR_MAX] = "";
    _dirty = NO;
    BOOL ok = _file && harness_save(_file, err);
    if (ok) { [self reload:str(_file->id)]; if (self.changed) self.changed(); }
    else [self fill:str(err)];
    return ok;
}
// Text is saved a moment after the last key, without touching what is being typed in.
- (void)typed {
    if (_filling || !_file || !_file->mine) return;
    _dirty = YES;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(flush) object:nil];
    [self performSelector:@selector(flush) withObject:nil afterDelay:0.6];
}
- (void)textDidChange:(NSNotification *)n { (void)n; [self typed]; }
- (void)controlTextDidChange:(NSNotification *)n { if (n.object == _name) [self typed]; }
// Return goes to the next line in the list of parameters, instead of pressing Add.
- (BOOL)control:(NSControl *)c textView:(NSTextView *)t doCommandBySelector:(SEL)s {
    if (s != @selector(insertNewline:) || ![c.identifier isEqualToString:@"lines"]) return NO;
    [t insertNewlineIgnoringFieldEditor:nil];
    return YES;
}
- (void)flush {
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(flush) object:nil];
    if (!_dirty || !_file) return;
    _dirty = NO;
    char err[ERR_MAX] = "";
    harness_set(&_file->name, _name.stringValue.UTF8String);
    harness_set(&_file->prompt, _prompt.string.UTF8String);
    BOOL ok = harness_save(_file, err);
    _error.stringValue = str(err);
    _error.hidden = ok;
    if (!ok) return;
    NSInteger row = _table.selectedRow;
    harness_list_free(_all, _count);
    _count = harness_list(&_all);
    _filling = YES;                              // a new name may have moved it
    for (size_t i = 0; i < _count; i++) if (!strcmp(_all[i].id, _file->id)) row = (NSInteger)i;
    [_table reloadData];
    [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row] byExtendingSelection:NO];
    _filling = NO;
    if (self.changed) self.changed();
}
- (void)windowWillClose:(NSNotification *)n { (void)n; [self flush]; }
- (void)extendsChanged:(id)sender {
    (void)sender;
    [self flush];
    NSString *old = strOrNil(_file->extends);
    harness_set(&_file->extends, [_extends.selectedItem.representedObject UTF8String]);
    if ([self save]) return;
    NSString *why = _error.stringValue;
    harness_set(&_file->extends, old.UTF8String);
    [self fill:why];
}
- (void)reasoningChanged:(id)sender {
    (void)sender;
    [self flush];
    NSInteger i = _reasoning.indexOfSelectedItem;
    harness_set(&_file->reasoning, i ? [@[@"off", @"low", @"high"][(NSUInteger)i - 1] UTF8String] : NULL);
    [self save];
}
- (void)toolChanged:(NSButton *)b { [self flush]; harness_switch_tool(_file, b.title.UTF8String, b.state == NSControlStateValueOn); [self save]; }
- (void)toggleInherited:(id)sender { (void)sender; _inherited.hidden = _showInherited.state != NSControlStateValueOn; }
- (void)ask:(NSString *)title about:(NSString *)about view:(NSView *)view buttons:(NSArray *)buttons focus:(NSView *)focus done:(void (^)(NSInteger button))done {
    NSAlert *a = [NSAlert new];
    a.messageText = title;
    a.informativeText = about;
    a.icon = symbol(@"wrench.and.screwdriver", @"");
    for (NSString *b in buttons) [a addButtonWithTitle:b];
    a.accessoryView = view;
    a.window.initialFirstResponder = focus;
    [a beginSheetModalForWindow:_window completionHandler:^(NSModalResponse r) { done(r - NSAlertFirstButtonReturn); }];
}
- (void)create:(id)sender {
    (void)sender;
    [self flush];
    if (!_file) return;
    NSString *id_ = str(_file->id);
    NSView *v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 440, 24)];
    NSTextField *name = field(@"", @"Name", v, 0, 22);
    [self ask:[NSString stringWithFormat:@"New harness from %@", str(_file->name)] about:@"It gets its instructions and tools, also when they change later. You add or remove what you want." view:v buttons:@[@"Create", @"Cancel"] focus:name done:^(NSInteger b) {
        if (!b && name.stringValue.length) [self create:name.stringValue from:id_ customize:NO];
    }];
}
- (void)create:(NSString *)name from:(NSString *)id_ customize:(BOOL)customize {
    char err[ERR_MAX] = "";
    harness_file *f = harness_new(id_.UTF8String, name.UTF8String, customize, err);
    if (!f) { [self fill:str(err)]; return; }
    harness_file_free(_file);
    _file = f;
    [self save];
}
- (void)own:(id)sender {                         // customize, restore the original, or throw away
    (void)sender;
    const harness_entry *e = [self entry];
    if (!e) return;
    [self flush];
    e = [self entry];
    if (!e->mine) { [self create:@"" from:str(e->id) customize:YES]; return; }
    size_t next = (size_t)(e - _all) + 1;
    if (!e->shipped && next < _count && _all[next].depth > e->depth) {
        [self fill:[NSString stringWithFormat:@"%@ extends this one: make it extend something else first.", str(_all[next].name)]];
        return;
    }
    char folder[1100];
    NSError *why = nil;
    harness_folder(e->id, folder, sizeof folder);
    if (![NSFileManager.defaultManager trashItemAtURL:[NSURL fileURLWithPath:str(folder)] resultingItemURL:nil error:&why]) { [self fill:why.localizedDescription]; return; }
    [self reload:str(e->id)];
    if (self.changed) self.changed();
}
- (void)reveal:(id)sender {
    (void)sender;
    const harness_entry *e = [self entry];
    if (!e) return;
    char folder[1100];
    harness_folder(e->id, folder, sizeof folder);
    NSString *path = e->mine ? str(folder) : [NSBundle.mainBundle.resourcePath stringByAppendingFormat:@"/harnesses/%@", str(e->id)];
    [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:path]]];
}

- (void)addCommand:(id)sender { (void)sender; [self command:NULL]; }
- (void)editCommand:(NSButton *)b { for (size_t i = 0; i < _file->command_count; i++) if ([b.identifier isEqualToString:str(_file->commands[i].name)]) { [self command:&_file->commands[i]]; return; } }
- (void)command:(const harness_command *)c {
    [self flush];
    NSString *old = c ? str(c->name) : nil;
    NSMutableArray *ps = [NSMutableArray new];
    for (size_t i = 0; c && i + 1 < c->param_count; i += 2) [ps addObject:[NSString stringWithFormat:@"%@: %@", str(c->params[i]), str(c->params[i + 1])]];
    NSView *v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 440, 290)];
    caption(@"Name", v, 272);
    NSTextField *name = field(old ?: @"", @"test", v, 248, 22);
    caption(@"What it does, for the model", v, 226);
    NSTextField *about = field(c ? str(c->description) : @"", @"Run the tests of the project.", v, 202, 22);
    caption(@"Shell command, run in the project folder", v, 180);
    NSTextField *run = field(c ? str(c->command) : @"", @"npm test -- \"$path\"", v, 136, 42);
    run.font = mono();
    caption(@"Parameters the model can give, one per line, as name: meaning", v, 114);
    NSTextField *params = field([ps componentsJoinedByString:@"\n"], @"path: one test file", v, 50, 62);
    params.cell.wraps = run.cell.wraps = YES;
    params.delegate = self;
    params.identifier = @"lines";
    NSButton *ask = check(@"Ask me before each use", !c || c->ask);
    ask.frame = NSMakeRect(0, 20, 440, 18);
    [v addSubview:ask];
    [self ask:c ? @"Command" : @"New command" about:@"A tool that runs one command. In the command a parameter is \"$name\", always in double quotes." view:v buttons:old ? @[@"Save", @"Cancel", @"Remove"] : @[@"Add", @"Cancel"] focus:name done:^(NSInteger b) {
        if (b == 1) return;
        if (b == 2) { harness_put_command(self->_file, old.UTF8String, NULL); [self save]; return; }
        NSCharacterSet *space = NSCharacterSet.whitespaceCharacterSet;
        NSMutableArray<NSString *> *list = [NSMutableArray new];
        for (NSString *l in linesOf(params.stringValue)) {
            NSRange colon = [l rangeOfString:@":"];
            [list addObject:[colon.length ? [l substringToIndex:colon.location] : l stringByTrimmingCharactersInSet:space]];
            [list addObject:colon.length ? [[l substringFromIndex:colon.location + 1] stringByTrimmingCharactersInSet:space] : @""];
        }
        const char **raw = calloc(list.count + 1, sizeof *raw);
        for (NSUInteger i = 0; i < list.count; i++) raw[i] = list[i].UTF8String;
        harness_command fresh = {.name = (char *)[name.stringValue stringByTrimmingCharactersInSet:space].UTF8String, .description = (char *)about.stringValue.UTF8String, .command = (char *)run.stringValue.UTF8String,
            .params = (char **)raw, .param_count = list.count, .ask = ask.state == NSControlStateValueOn};
        [self change:^{ harness_put_command(self->_file, old.UTF8String, &fresh); }];
        free(raw);
    }];
}
// Saves, or goes back to what is on disk and says why.
- (void)change:(void (^)(void))what {
    what();
    if ([self save]) return;
    NSString *why = _error.stringValue;
    [self open];
    [self fill:why];
}
- (void)addServer:(id)sender { (void)sender; [self server:NULL]; }
- (void)editServer:(NSButton *)b {
    for (size_t i = 0; i < _file->server_count; i++) for (size_t k = 0; k < _file->servers[i].tool_count; k++)
        if ([b.identifier isEqualToString:str(_file->servers[i].tools[k])]) { [self server:&_file->servers[i]]; return; }
}
- (void)server:(const harness_server *)s {
    [self flush];
    NSString *old = s ? str(s->command) : nil;
    ServerForm *form = [[ServerForm alloc] initWith:s];
    form.folder = self.folder ?: NSHomeDirectory();
    form.home = strOrNil(_file->folder) ?: @"";
    [self ask:s ? @"MCP server" : @"New MCP server" about:@"It is a program with your permissions: it can read your files and use the network. Add only one you trust." view:form.view buttons:old ? @[@"Save", @"Cancel", @"Remove"] : @[@"Add", @"Cancel"] focus:form->_command done:^(NSInteger b) {
        [form end];
        if (b == 1) return;
        if (b == 2) { harness_put_server(self->_file, old.UTF8String, NULL); [self save]; return; }
        NSArray<NSString *> *picked = [form picked];
        const char **raw = calloc(picked.count + 1, sizeof *raw);
        for (NSUInteger i = 0; i < picked.count; i++) raw[i] = picked[i].UTF8String;
        harness_server fresh = {.command = (char *)form->_command.stringValue.UTF8String, .tools = (char **)raw, .tool_count = picked.count, .ask = form->_ask.state == NSControlStateValueOn, .pictures = form->_pictures.state == NSControlStateValueOn};
        [self change:^{ harness_put_server(self->_file, old.UTF8String, &fresh); }];
        free(raw);
    }];
}
@end
