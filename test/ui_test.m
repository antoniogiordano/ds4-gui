// Drives the real window without a model or the user's clipboard.
#define main app_main
#include "../ui/main.m"
#undef main

#define CHECK(...) do { if (!(__VA_ARGS__)) { fprintf(stderr, "ui_test.m:%d: %s\n", __LINE__, #__VA_ARGS__); exit(1); } } while (0)

@interface FakeDrag : NSObject
@property NSPasteboard *draggingPasteboard;
@end
@implementation FakeDrag
@end

static void spin(BOOL (^done)(void)) {
    for (int i = 0; i < 300 && !done(); i++) [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    CHECK(done());
}
static void noDropsBelow(NSView *v) {            // or AppKit would give them the file
    for (NSView *c in v.subviews) { CHECK(!c.registeredDraggedTypes.count); noDropsBelow(c); }
}
static NSData *png(int w, int h) {
    NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    return [r representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}
static Event *event(int n, item_kind k) { Event *e = [Event new]; e.type = EV_ITEM; e.number = n; e.kind = k; e.text = e.name = e.title = @""; return e; }

static NSSplitViewItem *side0(NSSplitViewController *s);
@implementation App (Test)
- (void)runTest:(NSString *)out {
    _files = [NSMutableArray new];
    _io = dispatch_queue_create("files", DISPATCH_QUEUE_SERIAL);
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"think": @(THINK_HIGH), @"opening": @"", @"autoEdit": @YES}];
    _port = 1;
    _stick = YES;
    NSString *own = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    harness_dirs("harnesses", own.fileSystemRepresentation);
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"harness"];
    [self buildMenu];
    [self buildWindow];
    [_window orderOut:nil];
    NSString *tmp = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    CHECK([NSFileManager.defaultManager createDirectoryAtPath:tmp withIntermediateDirectories:YES attributes:nil error:nil]);
    NSString *kept = [NSUserDefaults.standardUserDefaults stringForKey:@"folder"];
    _chatsDir = [tmp stringByAppendingPathComponent:@"support/chats"];
    CHECK([self openFolder:tmp]);
    NSString *image = [tmp stringByAppendingPathComponent:@"photo é.png"], *note = [tmp stringByAppendingPathComponent:@"note.txt"];
    CHECK([png(1600, 800) writeToFile:image atomically:YES] && [@"hello" writeToFile:note atomically:YES encoding:NSUTF8StringEncoding error:nil]);

    for (NSString *title in @[@"Chat", @"Model"])  // our commands must not hit an AppKit method of the same name
        for (NSMenuItem *i in [NSApp.mainMenu itemWithTitle:title].submenu.itemArray)
            CHECK(i.separatorItem || [self respondsToSelector:i.action] && ![NSApp respondsToSelector:i.action] && ![_window respondsToSelector:i.action] && ![_input respondsToSelector:i.action]);

    NSString *ds = [tmp stringByAppendingPathComponent:@"ds"], *gguf = [ds stringByAppendingPathComponent:@"gguf"];
    CHECK([NSFileManager.defaultManager createDirectoryAtPath:gguf withIntermediateDirectories:YES attributes:nil error:nil]);
    CHECK([NSFileManager.defaultManager createFileAtPath:[ds stringByAppendingPathComponent:@"ds4-server"] contents:NSData.data attributes:@{NSFilePosixPermissions: @0755}]);
    setenv("DS4_DIR", ds.fileSystemRepresentation, 1);
    NSMenu *models = [NSApp.mainMenu itemWithTitle:@"Model"].submenu;
    NSInteger fixed = models.numberOfItems;
    [self menuNeedsUpdate:models];
    CHECK(models.numberOfItems == fixed + 2 && [models.itemArray[0].title hasPrefix:@"No models"]);
    for (NSString *f in @[@"Two.gguf", @"One.gguf"]) CHECK([@"GGUF" writeToFile:[gguf stringByAppendingPathComponent:f] atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    CHECK([NSFileManager.defaultManager createSymbolicLinkAtPath:[ds stringByAppendingPathComponent:@"ds4flash.gguf"] withDestinationPath:@"gguf/Two.gguf" error:nil]);
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"model"];
    for (int i = 0; i < 2; i++) [self menuNeedsUpdate:models]; // opening it again does not add them twice
    CHECK(models.numberOfItems == fixed + 3 && [models.itemArray[0].title isEqualToString:@"One  (0.0 GB)"] && models.itemArray[2].separatorItem);
    CHECK(!models.itemArray[0].state && models.itemArray[1].state && ![self modelPath]);
    _model.online = true;                        // what runs wins over what was chosen
    strcpy(_live.model, [models.itemArray[0].representedObject fileSystemRepresentation]);
    _bg = dispatch_queue_create("server", DISPATCH_QUEUE_SERIAL);
    [self chooseModel:models.itemArray[0]];
    dispatch_sync(_bg, ^{});
    [self menuNeedsUpdate:models];
    CHECK(_model.online && models.itemArray[0].state && !models.itemArray[1].state && [[self modelPath] hasSuffix:@"/gguf/One.gguf"]);
    _working = _chat;
    [self chooseModel:models.itemArray[1]];
    CHECK(_model.online && !_error.hidden && ![self validateMenuItem:models.itemArray[1]]);
    _working = nil;
    _startTried = YES;
    [self chooseModel:models.itemArray[1]];      // back to the default
    CHECK(!_model.online);
    dispatch_sync(_bg, ^{ CHECK(!self->_startTried); });
    CHECK(![self modelPath]);
    _startTried = YES;                           // nothing to start here
    for (int i = 0; i < 3; i++) { [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]]; dispatch_sync(_bg, ^{}); }
    _live = (live_info){0};
    [self fail:@""];

    DropView *root = _root;
    CHECK([root.registeredDraggedTypes containsObject:NSPasteboardTypeFileURL]);
    noDropsBelow(root);
    FakeDrag *drag = [FakeDrag new];
    NSPasteboard *pb = drag.draggingPasteboard = [NSPasteboard pasteboardWithUniqueName];
    [pb clearContents];
    [pb setString:@"only text" forType:NSPasteboardTypeString];
    CHECK([root draggingEntered:(id)drag] == NSDragOperationNone);
    [pb clearContents];
    CHECK([pb writeObjects:@[[NSURL fileURLWithPath:image], [NSURL fileURLWithPath:note], [NSURL fileURLWithPath:tmp]]]);
    CHECK([root draggingEntered:(id)drag] == NSDragOperationCopy);
    CHECK([root performDragOperation:(id)drag]); // model not ready yet
    CHECK(!_error.hidden && !_files.count);
    _model = (model_info){.online = true, .vision = true, .context = 32768};
    CHECK([root performDragOperation:(id)drag]);
    [root draggingEnded:(id)drag];
    spin(^{ return (BOOL)(self->_files.count == 2 && !self->_error.hidden); });
    CHECK([_error.stringValue containsString:@"folders"]);
    CHECK(_files[0]->file.kind == ATTACH_IMAGE && _files[0].image && !strcmp(_files[0]->file.name, "photo é.png"));
    CHECK(_files[1]->file.kind == ATTACH_TEXT && _send.enabled && !_fileRow.hidden);

    [pb clearContents];                          // an image without a file, as from a browser or a screenshot
    [pb setData:png(100, 100) forType:NSPasteboardTypePNG];
    [self attachPasteboard:pb];
    spin(^{ return (BOOL)(self->_files.count == 3); });
    [self dropFile:[self firstRemoveButton]];
    CHECK(_files.count == 2 && _files[0]->file.kind == ATTACH_TEXT);

    // The message box grows and shrinks; the opening is only used when the server can.
    NSSplitViewItem *side = _split.splitViewItems[0];
    side.collapsed = YES;
    [_window setContentSize:NSMakeSize(880, 900)];
    _input.string = [@"" stringByPaddingToLength:400 withString:@"riga\n" startingAtIndex:0];
    [_input didChangeText];
    CHECK(_inputHeight.constant > 250 && _inputHeight.constant <= 301);
    _input.string = @"";
    [_input didChangeText];
    CHECK(_inputHeight.constant == 56);
    [self buildSettings];
    _level.selectedSegment = THINK_LOW;
    [self levelChanged:nil];
    CHECK(_autoEdit.state == NSControlStateValueOn);
    [_autoEdit performClick:nil];
    CHECK(![NSUserDefaults.standardUserDefaults boolForKey:@"autoEdit"]);
    [_autoEdit performClick:nil];
    _opening.string = @"First of all:";
    [_opening didChangeText];
    CHECK([self level] == THINK_LOW && ![self opening].length && !_opening.editable);
    _model.inject = true;
    [self refresh];
    CHECK([[self opening] isEqualToString:@"First of all:"] && _opening.editable && [_window.subtitle containsString:@"reasoning low with opening"]);
    CHECK(![self textView:_opening doCommandBySelector:@selector(insertNewline:)]); // Return there must not send
    NSView *panel = _settings.contentViewController.view;
    [panel setFrameSize:panel.fittingSize];
    [panel layoutSubtreeIfNeeded];
    CHECK(panel.frame.size.width == 380 && panel.frame.size.height > 250);
    panel.wantsLayer = YES;
    panel.layer.backgroundColor = NSColor.windowBackgroundColor.CGColor;
    NSBitmapImageRep *shot = [panel bitmapImageRepForCachingDisplayInRect:panel.bounds];
    [panel cacheDisplayInRect:panel.bounds toBitmapImageRep:shot];
    [[shot representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingString:@"/ui-settings.png"] atomically:YES];
    CHECK([_window collectionBehavior] & NSWindowCollectionBehaviorFullScreenPrimary);
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"details"];
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"think"];
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"autoEdit"];
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"opening"];

    // Every kind of row, wide and narrow, light and dark.
    Event *u = event(1000, ITEM_USER);
    u.text = @"Guarda la foto";
    u.files = @[@[@"foto.png", _files[1].image], @[@"note.txt", NSNull.null]];
    [self handle:u from:_chat];
    [self handle:event(1001, ITEM_ASSISTANT) from:_chat];
    Event *a = [Event new]; a.type = EV_APPEND; a.number = 1001; a.field = FIELD_REASONING; a.text = @"thinking";
    [self handle:a from:_chat];
    a.field = FIELD_TEXT;
    for (NSString *s in @[@"## Title\nText **strong** with `co", @"says` and [link](https://example.com) [no](file:///etc)\n- one\n- two\n\n```js\nconst a = 1;", @"\n```\nend"]) { a.text = s; [self handle:a from:_chat]; }
    _working = _chat; _chat.busy = YES;
    Event *t = event(1002, ITEM_TOOL);
    t.name = @"bash"; t.title = @"make test"; t.detail = [@"" stringByPaddingToLength:4000 withString:@"make test && " startingAtIndex:0]; t.status = TOOL_WAITING;
    [self handle:t from:_chat];
    ToolRow *row = (ToolRow *)_chat.rows[@1002];
    CHECK(row.waiting && [_state.stringValue hasPrefix:@"Waiting for your ok"] && _spin.hidden && !_dot.hidden);
    t.status = TOOL_RUNNING;
    [self handle:t from:_chat];
    CHECK([_state.stringValue hasPrefix:@"Running bash make test"] && !_spin.hidden && _dot.hidden);
    _live = (live_info){.phase = LIVE_PREFILL, .seconds = 10, .cached = 2000, .prompt = 14000, .done = 5000, .context = 32768, .speed = 300, .prefill_tps = 300, .output_tps = 15.8, .gpu = 97, .cpu = 40, .memory = 14.2e9, .disk = 1.3e9, .pid = 1};
    strcpy(_live.model, "/m/NemoChonk-Nano-95B-A7B-Preview-Q8_0-TQ2-TQ2_5-block.gguf");
    [self refresh];
    CHECK([_window.subtitle hasPrefix:@"Code  ·  NemoChonk-Nano-95B-A7B-Preview-Q8_0-TQ2-TQ2_5-block  ·"]);
    _live.done = _live.cached;
    [self refreshBar];
    CHECK(_read.indeterminate && !_read.hidden);
    _live.done = 5000;
    [self refreshBar];
    CHECK(!_read.indeterminate && _read.doubleValue == 0.25);
    [self toggleDetails:nil];
    for (int i = 0; i < 4; i++) {
        _window.appearance = [NSAppearance appearanceNamed:i & 1 ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        [_window setContentSize:i < 2 ? NSMakeSize(880, 900) : NSMakeSize(460, 900)];
        [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.15]];
        CHECK(_chat.log.frame.size.width <= _scroll.contentView.bounds.size.width);
        [self refreshBar];
        [root layoutSubtreeIfNeeded];
        CHECK(_bar.frame.size.width == root.frame.size.width && [_state.stringValue hasPrefix:@"Reading 3,000 of 12,000"] && !_read.hidden);
        CHECK(_metrics.frame.size.width + 1 >= [_metrics.attributedStringValue size].width && NSMaxX(_more.frame) <= _bar.frame.size.width); // nothing cut
        CHECK([_metrics.stringValue containsString:@"RAM"] == (i < 2));
        if (i == 2) [self toggleDetails:nil];
        CHECK(NSMaxY(_scroll.contentView.bounds) >= _scroll.documentView.frame.size.height - 1); // follows the end
        NSBitmapImageRep *r = [root bitmapImageRepForCachingDisplayInRect:root.bounds];
        [root cacheDisplayInRect:root.bounds toBitmapImageRep:r];
        [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingFormat:@"/ui-%d.png", i] atomically:YES];
    }
    NSString *deep = [tmp stringByAppendingPathComponent:@"a-project-with-a-rather-long-name/another-folder/my-project"];
    CHECK([NSFileManager.defaultManager createDirectoryAtPath:deep withIntermediateDirectories:YES attributes:nil error:nil]);
    _working = nil; _chat.busy = NO;
    [self clearLog];                             // a new chat: the session can be chosen
    CHECK(!_start.hidden && _harness.numberOfItems == 10 && [_harness itemAtIndex:2].indentationLevel == 2);
    if ([NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"org.blenderfoundation.blender"]) CHECK(![_harness itemAtIndex:3].image.template && [_harness itemAtIndex:3].image.size.width == 16); // the icon of the app
    CHECK([_harness itemAtIndex:2].image.template && harnessIcon(@"no.such.app", @"").template && harnessIcon(@"", @""));
    [_harness selectItemAtIndex:2];
    _model.online = _model.vision = true;
    [self harnessChanged:nil];
    CHECK(!strcmp(agent_harness(_chat.agent)->id, "3d-modeling") && [_window.subtitle hasPrefix:@"3D Modeling"] && [_empty.stringValue containsString:@"model"]);
    [root layoutSubtreeIfNeeded];
    NSBitmapImageRep *first = [root bitmapImageRepForCachingDisplayInRect:root.bounds];
    [root cacheDisplayInRect:root.bounds toBitmapImageRep:first];
    [[first representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingString:@"/ui-start.png"] atomically:YES];
    Event *seen = event(2000, ITEM_TOOL);
    seen.name = @"look"; seen.title = @"cup.py"; seen.status = TOOL_OK;
    seen.files = @[@[@"view.png", [[NSImage alloc] initWithData:png(640, 640)]]];
    [self handle:seen from:_chat];
    [root layoutSubtreeIfNeeded];
    CHECK(_start.hidden && _chat.rows[@2000].view.frame.size.height > 420); // the picture is in sight
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"harness"];
    [_window setContentSize:NSMakeSize(460, 700)];
    _folder.stringValue = deep;
    [root layoutSubtreeIfNeeded];
    CHECK(_folder.frame.size.height > 1.5 * _folder.font.pointSize * 1.2 && [_folder.cell cellSizeForBounds:NSMakeRect(0, 0, _folder.frame.size.width, 1000)].height <= _folder.frame.size.height + 1); // whole path visible
    CGFloat widths[][2] = {{460, 420}, {880, 780}, {1470, 1029}, {2560, 1300}};
    for (int i = 0; i < 4; i++) {
        [_window setContentSize:NSMakeSize(widths[i][0], 700)];
        [root layoutSubtreeIfNeeded];
        if (fabs(_chat.log.frame.size.width - widths[i][1]) > 20 || fabs(_chat.log.frame.size.width - _input.enclosingScrollView.superview.superview.superview.frame.size.width) > 20)
            fprintf(stderr, "window %g: column %g\n", widths[i][0], _chat.log.frame.size.width);
        CHECK(fabs(_chat.log.frame.size.width - widths[i][1]) <= 20);
        if (i == 2) {
            NSBitmapImageRep *r = [root bitmapImageRepForCachingDisplayInRect:root.bounds];
            _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
            [root cacheDisplayInRect:root.bounds toBitmapImageRep:r];
            [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingString:@"/ui-wide.png"] atomically:YES];
        }
    }
    [pb releaseGlobally];
    [NSUserDefaults.standardUserDefaults removeObjectForKey:@"details"];
    [self harnessTest:out];
    [NSFileManager.defaultManager removeItemAtPath:own error:nil];
    [self chatsTest:tmp out:out];
    [NSUserDefaults.standardUserDefaults setObject:kept forKey:@"folder"];
    [_chat close];
    [NSFileManager.defaultManager removeItemAtPath:tmp error:nil];
    puts("ok ui");
}
- (void)picture:(NSString *)path {
    NSView *v = _split.view;
    [v layoutSubtreeIfNeeded];
    NSBitmapImageRep *r = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:r];
    [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
}
static NSString *saved(NSString *dir, NSString *folder, const char *title, const char *mode) {
    char err[ERR_MAX] = "", *file = NULL;
    int fd = chat_create(dir.fileSystemRepresentation, folder.fileSystemRepresentation, title, mode, &file, err);
    CHECK(fd >= 0);
    buf b = {0};
    buf_puts(&b, "{\"m\":{\"role\":\"system\",\"content\":\"s\"}}\n{\"id\":1,\"user\":\"");
    buf_puts(&b, title);
    buf_puts(&b, "\",\"files\":[]}\n{\"id\":2,\"think\":\"thinking\",\"text\":\"Done.\"}\n{\"stat\":[1234,1234,0]}");
    CHECK(chat_write(fd, &b));
    close(fd);
    NSString *s = str(file);
    free(file);
    return s;
}
- (void)harnessTest:(NSString *)out {
    [self clearLog];
    [_harness selectItemAtIndex:_harness.numberOfItems - 1]; // Edit Harnesses…
    [self harnessChanged:nil];
    Harnesses *w = _harnesses;
    NSWindow *window = [w valueForKey:@"_window"];
    NSTableView *table = [w valueForKey:@"_table"];
    NSButton *own = [w valueForKey:@"_own"];
    NSTextView *prompt = [w valueForKey:@"_prompt"];
    NSStackView *tools = [w valueForKey:@"_tools"];
    [window orderOut:nil];
    CHECK([_harness.selectedItem.representedObject length] && table.numberOfRows == 8 && [own.title isEqualToString:@"Customize"] && !prompt.editable);
    NSInteger (^row)(NSString *) = ^NSInteger(NSString *name) {
        for (NSInteger i = 0; i < table.numberOfRows; i++) if ([((NSTableCellView *)[w tableView:table viewForTableColumn:nil row:i]).textField.stringValue isEqualToString:name]) return i;
        return -1;
    };
    NSButton * (^tool)(NSString *) = ^NSButton *(NSString *name) {
        for (NSStackView *l in tools.arrangedSubviews) if ([((NSButton *)l.arrangedSubviews[0]).title isEqualToString:name]) return l.arrangedSubviews[0];
        return nil;
    };
    [table selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row(@"Python")] byExtendingSelection:NO];
    CHECK(tool(@"test") && !tool(@"test").enabled);
    [w create:@"Django" from:@"python" customize:NO];
    CHECK(table.numberOfRows == 9 && table.selectedRow == row(@"Django") && prompt.editable && tool(@"bash").enabled);
    CHECK(_harness.numberOfItems == 11 && [_harness itemAtIndex:5].indentationLevel == 3); // the start screen follows
    [_harness selectItemAtIndex:5];
    [self harnessChanged:nil];
    prompt.string = @"Use Django.";
    [w textDidChange:[NSNotification notificationWithName:@"x" object:nil]];
    [tool(@"bash") performClick:nil];            // saves the text first
    const harness *h = agent_harness(_chat.agent);
    CHECK(!strcmp(h->id, "django") && strstr(h->prompt, "Use Django.") && strstr(h->prompt, "Use uv") && !harness_find(h, "bash") && harness_find(h, "test"));
    CHECK(tool(@"bash").state == NSControlStateValueOff && [prompt.string isEqualToString:@"Use Django."]);
    NSPopUpButton *reasoning = [w valueForKey:@"_reasoning"];
    CHECK(reasoning.enabled && [reasoning.titleOfSelectedItem isEqualToString:@"As in Settings"]);
    [reasoning selectItemWithTitle:@"Off"];
    [w reasoningChanged:nil];
    CHECK([reasoning.titleOfSelectedItem isEqualToString:@"Off"] && agent_harness(_chat.agent)->think == THINK_OFF && [self used] == THINK_OFF && [_levelNote.stringValue hasPrefix:@"Not used in this chat: Django"]);
    [w create:@"Calm" from:@"django" customize:NO];
    CHECK([reasoning.titleOfSelectedItem isEqualToString:@"Inherited (off)"]);
    char calm[1100];
    harness_folder("calm", calm, sizeof calm);
    CHECK([NSFileManager.defaultManager removeItemAtPath:str(calm) error:nil]);
    [w reload:@"django"];
    [reasoning selectItemAtIndex:0];
    [w reasoningChanged:nil];
    CHECK(agent_harness(_chat.agent)->think == THINK_UNSET && [reasoning.titleOfSelectedItem isEqualToString:@"As in Settings"]);
    [window setContentSize:NSMakeSize(900, 760)];
    [((NSButton *)[w valueForKey:@"_showInherited"]) performClick:nil];
    [window.contentView layoutSubtreeIfNeeded];
    [window.contentView layoutSubtreeIfNeeded];
    CHECK(window.contentView.frame.size.height > 700);
    window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    window.backgroundColor = NSColor.windowBackgroundColor;
    NSBitmapImageRep *r = [window.contentView bitmapImageRepForCachingDisplayInRect:window.contentView.bounds];
    [window.contentView cacheDisplayInRect:window.contentView.bounds toBitmapImageRep:r];
    [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingString:@"/ui-harnesses.png"] atomically:YES];
    // The two forms: what is typed ends up in the harness.
    for (int k = 0; k < 2; k++) {
        if (k) [w addServer:nil]; else [w addCommand:nil];
        NSWindow *sheet = window.attachedSheet;
        CHECK(sheet);
        NSMutableArray<NSTextField *> *fields = [NSMutableArray new];
        NSMutableArray<NSButton *> *buttons = [NSMutableArray new];
        NSMutableArray<NSView *> *todo = [NSMutableArray arrayWithObject:sheet.contentView];
        while (todo.count) {
            NSView *v = todo.lastObject;
            [todo removeLastObject];
            [todo addObjectsFromArray:v.subviews];
            if ([v isKindOfClass:NSTextField.class] && ((NSTextField *)v).editable) [fields addObject:(NSTextField *)v];
            if ([v isKindOfClass:NSButton.class]) [buttons addObject:(NSButton *)v];
        }
        [fields sortUsingComparator:^(NSView *x, NSView *y) { return [@(y.frame.origin.y) compare:@(x.frame.origin.y)]; }];
        NSButton * (^button)(NSString *) = ^NSButton *(NSString *t) { for (NSButton *b in buttons) if ([b.title isEqualToString:t]) return b; return nil; };
        CHECK(fields.count == (k ? 1 : 4));
        if (!k) {
            NSTextView *typing = [NSTextView new];
            CHECK([w control:fields[3] textView:typing doCommandBySelector:@selector(insertNewline:)] && [typing.string isEqualToString:@"\n"] && ![w control:fields[0] textView:typing doCommandBySelector:@selector(insertNewline:)]);
            fields[0].stringValue = @"lint"; fields[1].stringValue = @"Check the style."; fields[2].stringValue = @"ruff check \"$path\""; fields[3].stringValue = @"path: a file\nlevel : how strict";
        } else {
            fields[0].stringValue = @"read -r l; echo '{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}'; read -r l; read -r l; echo '{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"look_up\",\"description\":\"Finds a page\"},{\"name\":\"other\"}]}}'; sleep 5";
            [button(@"List Its Tools") performClick:nil];
            spin(^{ return button(@"List Its Tools").enabled; });
            [todo addObject:sheet.contentView];
            while (todo.count) { NSView *v = todo.lastObject; [todo removeLastObject]; [todo addObjectsFromArray:v.subviews]; if ([v isKindOfClass:NSButton.class]) [buttons addObject:(NSButton *)v]; }
            CHECK(button(@"look_up") && button(@"other"));
            button(@"look_up").state = NSControlStateValueOn;
        }
        [sheet.contentView layoutSubtreeIfNeeded];
        NSBitmapImageRep *f = [sheet.contentView bitmapImageRepForCachingDisplayInRect:sheet.contentView.bounds];
        [sheet.contentView cacheDisplayInRect:sheet.contentView.bounds toBitmapImageRep:f];
        [[f representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[out stringByAppendingFormat:@"/ui-form-%d.png", k] atomically:YES];
        [button(@"Add") performClick:nil];
        spin(^{ return (BOOL)!window.attachedSheet; });
        spin(^{ return (BOOL)(tool(k ? @"look_up" : @"lint") != nil); });
    }
    harness *made = harness_load("django");
    CHECK(!made->problem && !harness_find(made, "other") && harness_find(made, "look_up")->ask && !strcmp(harness_find(made, "lint")->command, "ruff check \"$path\"") && strstr(harness_find(made, "lint")->json, "\"level\":{\"type\":\"string\",\"description\":\"how strict\"}"));
    harness_free(made);
    NSPopUpButton *extends = [w valueForKey:@"_extends"];
    [table selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row(@"Python")] byExtendingSelection:NO];
    [own performClick:nil];                      // Customize
    CHECK([own.title isEqualToString:@"Restore Original"] && !extends.enabled && table.numberOfRows == 9);
    [window close];
    [self clearLog];
}
- (void)chatsTest:(NSString *)tmp out:(NSString *)out {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *cups = [tmp stringByAppendingPathComponent:@"cups"], *site = [tmp stringByAppendingPathComponent:@"site"];
    for (NSString *d in @[cups, site]) CHECK([fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil]);
    [self readList];
    CHECK(!_list.count);                         // nobody wrote anything yet
    NSString *a = saved(_chatsDir, cups, "A cup with a handle", "3d-modeling"), *b = saved(_chatsDir, site, "Fix the login page of the site, which breaks on small screens", "code"), *c = saved(_chatsDir, cups, "A phone stand", "blender");
    NSArray *files = @[a, b, c];
    for (NSUInteger i = 0; i < 3; i++) CHECK([fm setAttributes:@{NSFileModificationDate: [NSDate dateWithTimeIntervalSinceNow:(double)i * 10 - 100]} ofItemAtPath:files[i] error:nil]);
    [self readList];
    NSArray *want = @[@"", c, a, @"", b];
    CHECK(_list.count == 5 && _side.numberOfRows == 5 && _side.selectedRow == -1);
    for (NSUInteger i = 0; i < 5; i++) CHECK([_list[i].file ?: @"" isEqualToString:want[i]]);
    CHECK(![self tableView:_side shouldSelectRow:0] && [self tableView:_side shouldSelectRow:1]);

    [_side selectRowIndexes:[NSIndexSet indexSetWithIndex:2] byExtendingSelection:NO]; // as a click does
    spin(^{ return (BOOL)(self->_chat.rows.count == 2); });
    CHECK([_chat.file isEqualToString:a] && _start.hidden && !strcmp(agent_harness(_chat.agent)->id, "3d-modeling") && _chat.tokens == 1234 && [_window.title isEqualToString:@"cups"] && _side.selectedRow == 2);
    Chat *working = _chat;
    _working = _chat; _chat.busy = YES;
    _model.online = true;
    _live = (live_info){.phase = LIVE_THINK, .seconds = 12};
    [self refresh];
    CHECK(!_chat.tail.hidden && _chat.doing.stringValue.length && _send.enabled);

    // Another chat while that one works.
    [_side selectRowIndexes:[NSIndexSet indexSetWithIndex:4] byExtendingSelection:NO];
    spin(^{ return (BOOL)(self->_chat.rows.count == 2); });
    _input.string = @"hello";
    [self refresh];
    CHECK([_chat.file isEqualToString:b] && _working == working && working.agent && !_send.enabled && _chat.tail.hidden && [_hint.stringValue hasPrefix:@"Another chat"]);
    _input.string = @"";
    Event *q = event(50, ITEM_TOOL);             // it asks something meanwhile
    q.name = @"ask"; q.title = @"Which color should the cup be?"; q.options = @[@"White", @"Blue, like the picture", @"Green"]; q.status = TOOL_WAITING;
    [self handle:q from:working];
    CHECK([_state.stringValue hasPrefix:@"Waiting for your answer"] && _chat.rows.count == 2);
    [_side selectRowIndexes:[NSIndexSet indexSetWithIndex:2] byExtendingSelection:NO];
    CHECK(_chat == working && _chat.tail.hidden);

    AskRow *ask = (AskRow *)_chat.rows[@50];
    __block unsigned got = 99;
    __block NSString *text = nil;
    __block int answers = 0;
    ask.answer = ^(unsigned picked, NSString *other) { got = picked; text = other; answers++; };
    NSArray<NSButton *> *picks = [ask valueForKey:@"_picks"];
    NSButton *own = [ask valueForKey:@"_own"], *ok = [ask valueForKey:@"_ok"];
    NSTextField *other = [ask valueForKey:@"_other"];
    CHECK(picks.count == 3 && !ok.enabled);
    [picks[1] performClick:nil];
    CHECK(ok.enabled);
    other.stringValue = @"Red";
    [ask controlTextDidChange:[NSNotification notificationWithName:@"" object:other]];
    CHECK(own.state && !picks[1].state && ok.enabled); // one answer only
    [picks[0] performClick:nil];
    CHECK(!own.state && picks[0].state);
    side0(_split).collapsed = NO;
    [_window setContentSize:NSMakeSize(1100, 700)];
    for (int i = 0; i < 2; i++) {
        _window.appearance = [NSAppearance appearanceNamed:i ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.3]];
        [self picture:[out stringByAppendingFormat:@"/ui-chats-%d.png", i]];
    }
    CHECK(_side.enclosingScrollView.frame.size.width >= 180 && _root.frame.size.width >= 460 && _root.frame.size.width < 930);
    [ok performClick:nil];
    CHECK(answers == 1 && got == 1 && !text && !ok.enabled);
    q.number = 51; q.multiple = YES;
    [self handle:q from:working];
    ask = (AskRow *)_chat.rows[@51];
    ask.answer = ^(unsigned picked, NSString *o) { got = picked; text = o; answers++; };
    picks = [ask valueForKey:@"_picks"];
    [picks[0] performClick:nil];
    [picks[2] performClick:nil];
    ((NSTextField *)[ask valueForKey:@"_other"]).stringValue = @" and a heart ";
    [ask controlTextDidChange:[NSNotification notificationWithName:@"" object:nil]];
    [_window setContentSize:NSMakeSize(1100, 700)];
    [self picture:[out stringByAppendingString:@"/ui-ask.png"]];
    [(NSButton *)[ask valueForKey:@"_ok"] performClick:nil];
    CHECK(answers == 2 && got == 5 && [text isEqualToString:@"and a heart"]);
    q.number = 50; q.status = TOOL_OK; q.output = @"The user chose: \"White\"";
    [self handle:q from:working];
    q.number = 51;
    [self handle:q from:working];

    // It ends while another chat is open: closed, and marked as news.
    [_side selectRowIndexes:[NSIndexSet indexSetWithIndex:4] byExtendingSelection:NO];
    Event *end = [Event new];
    end.type = EV_STATUS;
    [self handle:end from:working];
    CHECK(!_working && !working.agent && [_news containsObject:a] && [_chat.file isEqualToString:b]);
    CHECK(_list.count == 5);
    [self newChatThere:({ NSButton *x = [NSButton new]; x.tag = 0; x; })];
    CHECK(!_chat.file && [_window.title isEqualToString:@"cups"] && _side.selectedRow == -1 && !_start.hidden);
    [fm removeItemAtPath:c error:nil];           // gone behind our back
    [self openChat:c];
    CHECK(!_error.hidden && !_chat.file);
    [_window setContentSize:NSMakeSize(1100, 700)];
}
static NSSplitViewItem *side0(NSSplitViewController *s) { return s.splitViewItems[0]; }
- (NSButton *)firstRemoveButton { return (NSButton *)((NSStackView *)_fileRow.arrangedSubviews[0]).arrangedSubviews[1]; }
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        CHECK(argc == 2);
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyProhibited;
        [[App new] runTest:str(argv[1])];
    }
    return 0;
}
