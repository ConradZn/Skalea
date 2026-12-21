// clang -fobjc-arc -framework Cocoa tests/finder_drag_event.m -o /tmp/finder_drag_event
// Run in a GUI session. Only posts to this process's private application queue.
#import <Cocoa/Cocoa.h>

static NSPoint queuedLocation(NSPoint point, NSInteger number) {
    NSEvent *event = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged
        location:point modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
        windowNumber:number context:nil eventNumber:0 clickCount:1 pressure:1.0];
    [NSApp postEvent:event atStart:YES];
    NSEvent *queued = [NSApp nextEventMatchingMask:NSEventMaskLeftMouseDragged
        untilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]
        inMode:NSEventTrackingRunLoopMode dequeue:YES];
    if (!queued.CGEvent)
        exit(2);
    return CGEventGetLocation(queued.CGEvent);
}

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        const NSPoint origins[] = {{587,104}, {11,262}, {10,211}, {0,270}, {622,211}, {0,0}};
        for (size_t i = 0; i < sizeof(origins) / sizeof(*origins); ++i) {
            NSRect frame = {origins[i], {818,447}};
            NSWindow *window = [[NSWindow alloc] initWithContentRect:frame
                styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
            if (window.visible || window.windowNumber <= 0)
                return 3;
            NSPoint point = NSMakePoint(408,214);
            NSPoint local = [window convertPointFromScreen:point];
            NSPoint control = queuedLocation(local, window.windowNumber);
            NSPoint original = queuedLocation(point, window.windowNumber);
            NSPoint fixed = queuedLocation(point, 0);
            NSPoint origin = window.frame.origin;
            printf("Origin %.1f %.1f, original delta %.1f %.1f, corrected delta %.1f %.1f\n",
                origin.x, origin.y, original.x-control.x, control.y-original.y,
                fixed.x-control.x, control.y-fixed.y);
            if (fabs(original.x-control.x-origin.x) > .01 ||
                fabs(control.y-original.y-origin.y) > .01 ||
                fabs(fixed.x-control.x) > .01 || fabs(fixed.y-control.y) > .01)
                return 1;
        }
    }
    return 0;
}
