// Runs the patch of sequoia/coreui.py on the CoreUI of this process only. Draws into
// bitmaps: there is no window.
//   python3 -I tests/coreui_webcore_bytes.py
//   clang -arch x86_64 -Wall -Wno-deprecated-declarations -Ibuild tests/test_coreui.m -framework Cocoa -framework Carbon -o build/test_coreui
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <objc/message.h>
#undef NDEBUG
#include <assert.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include "test_coreui.h"

extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);
static uint8_t *image;
static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t addr = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t len = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - addr;
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}
static void apply(bool on) {
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(*kPatches); i++) {
		const uint8_t *now = image + kPatches[i].at;
		// A cave (zeros on disk) may hold the shorter one of the running kext.
		bool cave = true;
		for (uint32_t k = 0; k < kPatches[i].size; k++) cave &= !kPatches[i].from[k];
		assert(cave || !memcmp(now, kPatches[i].from, kPatches[i].size) || !memcmp(now, kPatches[i].to, kPatches[i].size) ||
		       !memcmp(now, kPatches[i].live, kPatches[i].size));
		poke(kPatches[i].at, on ? kPatches[i].to : kPatches[i].from, kPatches[i].size);
	}
}
static void find(const char *name) {
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strstr(_dyld_get_image_name(i), name)) image = (uint8_t *)_dyld_get_image_header(i);
	assert(image);
}

// From kField on: controls the patches must leave alone. For the search and rounded
// text fields, pop-up and push buttons, state 1 is the mask AppKit draws the focus
// ring around.
enum { kPoints = 40, kHelp = 6, kSlider = 7, kCombo = 8, kDial = 9, kComboRtl = 10, kSearch = 11, kRound = 12, kPopup = 13, kPush = 14, kField = 15, kKinds = 16 };
static const char *kNames[] = {"check", "check small", "check mini", "radio", "radio small", "radio mini", "help", "slider", "combo", "dial", "combo right to left", "search field", "rounded field", "popup", "push", "text field"};

static NSBitmapImageRep *draw(int kind, int state, double scale, bool hitheme) {
	const int px = ceil(kPoints * scale);
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:px pixelsHigh:px
		bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:px * 4 bitsPerPixel:32];
	CGContextRef c = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
	CGContextScaleCTM(c, scale, scale);
	if (hitheme) {
		static OSStatus (*button)(const HIRect *, const HIThemeButtonDrawInfo *, CGContextRef, HIThemeOrientation, HIRect *);
		if (!button) button = dlsym(RTLD_DEFAULT, "HIThemeDrawButton");
		const ThemeButtonKind kinds[] = {kThemeCheckBox, kThemeSmallCheckBox, kThemeMiniCheckBox, kThemeRadioButton, kThemeSmallRadioButton, kThemeMiniRadioButton};
		HIThemeButtonDrawInfo info = {0, kThemeStateActive, kinds[kind], state ? kThemeButtonOn : kThemeButtonOff, 0};
		HIRect r = CGRectMake(10, 10, 18, 18);
		assert(button(&r, &info, c, kHIThemeOrientationNormal, NULL) == 0);
		return rep;
	}
	NSControl *v;
	if (kind == kSlider || kind == kDial) {
		NSSlider *sl = [[NSSlider alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		if (kind == kDial) sl.sliderType = NSSliderTypeCircular;
		v = sl;
		v.doubleValue = 0.5;
	} else if (kind == kCombo || kind == kComboRtl) {
		v = [[NSComboBox alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		if (kind == kComboRtl) v.userInterfaceLayoutDirection = NSUserInterfaceLayoutDirectionRightToLeft;
	} else if (kind == kSearch || kind == kRound) {
		NSTextField *f = [[(kind == kSearch ? NSSearchField.class : NSTextField.class) alloc] initWithFrame:NSMakeRect(0, 0, kPoints, 28)];
		f.controlSize = NSControlSizeLarge;
		f.bezelStyle = NSTextFieldRoundedBezel;
		f.bezeled = YES;
		((NSCell *)f.cell).showsFirstResponder = state;
		v = f;
	} else if (kind == kPopup) {
		v = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints) pullsDown:NO];
	} else if (kind == kPush) {
		NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		b.bezelStyle = NSBezelStyleRounded;
		b.title = @"";
		v = b;
	} else if (kind == kField) {
		v = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
	} else {
		NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		b.buttonType = kind == kHelp ? NSButtonTypeMomentaryLight : kind < 3 ? NSButtonTypeSwitch : NSButtonTypeRadio;
		if (kind == kHelp) b.bezelStyle = NSBezelStyleHelpButton;
		else b.controlSize = (NSControlSize[]){NSControlSizeRegular, NSControlSizeSmall, NSControlSizeMini}[kind % 3];
		b.title = @"";
		b.state = state;
		v = b;
	}
	[NSGraphicsContext saveGraphicsState];
	NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:c flipped:YES];
	if (state && kind >= kSearch && kind <= kPush) [v.cell drawFocusRingMaskWithFrame:v.bounds inView:v];
	else [v.cell drawWithFrame:v.bounds inView:v];
	[NSGraphicsContext restoreGraphicsState];
	return rep;
}

// What was drawn, whatever its position: the sum of the alpha in pt^2 and its spread
// (standard deviation) in pt. Scaling keeps both; cutting off or enlarging does not.
typedef struct { double sum, x, y; } Ink;
static Ink ink(NSBitmapImageRep *rep, double scale) {
	double s = 0, sx = 0, sy = 0, sxx = 0, syy = 0;
	for (int y = 0; y < rep.pixelsHigh; y++)
		for (int x = 0; x < rep.pixelsWide; x++) {
			const double a = rep.bitmapData[y * rep.bytesPerRow + x * 4 + 3] / 255.;
			s += a, sx += a * x, sy += a * y, sxx += a * x * x, syy += a * y * y;
		}
	assert(s > 0);
	return (Ink){s / scale / scale, sqrt(sxx / s - sx * sx / s / s) / scale, sqrt(syy / s - sy * sy / s / s) / scale};
}
static double error(Ink a, Ink b) {
	return fmax(fabs(a.sum / b.sum - 1), fmax(fabs(a.x / b.x - 1), fabs(a.y / b.y - 1)));
}
static bool same(NSBitmapImageRep *a, NSBitmapImageRep *b) {
	return !memcmp(a.bitmapData, b.bitmapData, a.bytesPerRow * a.pixelsHigh);
}

// Every AppKit control in four sizes, its picture and its focus ring mask, and the
// CoreUI widgets of the list by name: at 1.5 none may be further from 2x than with
// Apple's code, and 1x and 2x must not change by a byte.
static NSView *make(int kind, NSControlSize cs) {
	const NSRect r = NSMakeRect(0, 0, 100, 40);
	if (kind < 13) { // buttons, by bezel style
		const NSBezelStyle styles[] = {1, 2, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
		NSButton *b = [[NSButton alloc] initWithFrame:r];
		b.bezelStyle = styles[kind], b.controlSize = cs, b.title = @"";
		[b sizeToFit];
		if (b.frame.size.width < 40) [b setFrameSize:NSMakeSize(MAX(b.frame.size.width, 20), b.frame.size.height)];
		return b;
	}
	if ((kind -= 13) < 8) { // pop-up buttons, the last but one a pull-down
		const NSBezelStyle styles[] = {1, 10, 11, 12, 13, 2, 1, 6};
		NSPopUpButton *b = [[NSPopUpButton alloc] initWithFrame:r pullsDown:kind == 6];
		b.bezelStyle = styles[kind], b.controlSize = cs;
		[b sizeToFit];
		[b setFrameSize:NSMakeSize(80, b.frame.size.height)];
		return b;
	}
	if ((kind -= 8) < 9) {
		NSSegmentedControl *s = [NSSegmentedControl segmentedControlWithLabels:@[@" ", @" ", @" "] trackingMode:NSSegmentSwitchTrackingSelectOne target:nil action:nil];
		s.segmentStyle = kind, s.controlSize = cs, s.selectedSegment = 0;
		[s sizeToFit];
		return s;
	}
	NSControl *v;
	NSSize size = NSMakeSize(100, 0);
	switch (kind - 9) {
	case 0: v = [[NSTextField alloc] initWithFrame:r]; break;
	case 1: v = [[NSTextField alloc] initWithFrame:r]; ((NSTextField *)v).bezelStyle = NSTextFieldRoundedBezel; break;
	case 2: v = [[NSSearchField alloc] initWithFrame:r]; break;
	case 3: v = [[NSComboBox alloc] initWithFrame:r]; break;
	case 4: v = [[NSStepper alloc] initWithFrame:r]; size = NSZeroSize; break;
	case 5: v = [[NSColorWell alloc] initWithFrame:r]; size = NSMakeSize(44, 24); break;
	case 6: v = [[NSLevelIndicator alloc] initWithFrame:r]; break;
	case 7: {
		NSProgressIndicator *p = [[NSProgressIndicator alloc] initWithFrame:r];
		p.indeterminate = NO, p.doubleValue = 50, p.controlSize = cs;
		[p sizeToFit];
		[p setFrameSize:NSMakeSize(100, MAX(p.frame.size.height, 6))];
		return p;
	}
	case 8: {
		NSScroller *s = [[NSScroller alloc] initWithFrame:NSMakeRect(0, 0, 16, 60)];
		s.scrollerStyle = NSScrollerStyleLegacy, s.knobProportion = .5, s.enabled = YES;
		return s;
	}
	default: return nil;
	}
	v.controlSize = cs;
	[v sizeToFit];
	[v setFrameSize:NSMakeSize(size.width ?: v.frame.size.width, size.height ?: v.frame.size.height)];
	return v;
}
static NSBitmapImageRep *bitmap(int w, int h) {
	return [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h
		bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:w * 4 bitsPerPixel:32];
}
static CGFloat width; // of the control, when not its usual one
static NSBitmapImageRep *control(int kind, NSControlSize cs, bool mask, double scale) {
	NSView *v = make(kind, cs);
	if (width) [v setFrameSize:NSMakeSize(width, v.frame.size.height)];
	NSBitmapImageRep *rep = bitmap(ceil((v.frame.size.width + 20) * scale), ceil((v.frame.size.height + 20) * scale));
	CGContextRef c = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
	CGContextTranslateCTM(c, 0, rep.pixelsHigh);
	CGContextScaleCTM(c, scale, -scale);
	CGContextTranslateCTM(c, 10, 10);
	[NSGraphicsContext saveGraphicsState];
	NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:c flipped:v.isFlipped];
	if (!v.isFlipped) CGContextTranslateCTM(c, 0, v.frame.size.height), CGContextScaleCTM(c, 1, -1);
	NSCell *cell = [v isKindOfClass:NSControl.class] ? ((NSControl *)v).cell : nil;
	if (mask) {
		cell.showsFirstResponder = YES;
		[NSColor.blackColor set];
		if ([v isKindOfClass:NSTextField.class]) [cell drawFocusRingMaskWithFrame:v.bounds inView:v];
		else [v drawFocusRingMask];
	} else if (cell && ![v isKindOfClass:NSScroller.class] && ![v isKindOfClass:NSColorWell.class]) [cell drawWithFrame:v.bounds inView:v];
	else [v drawRect:v.bounds];
	[NSGraphicsContext restoreGraphicsState];
	return rep;
}
static NSBitmapImageRep *widget(NSDictionary *options, double scale, bool dark) {
	NSBitmapImageRep *rep = bitmap(160 * scale, 100 * scale);
	CGContextRef c = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
	CGContextScaleCTM(c, scale, scale);
	((void (*)(id, SEL, CGRect, CGContextRef, id))objc_msgSend)([NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua],
		NSSelectorFromString(@"_drawInRect:context:options:"), CGRectMake(20, 20, 120, 60), c, options);
	return rep;
}
typedef struct { double sum, x0, y0, x1, y1; } Box;
static Box box(NSBitmapImageRep *rep, double s) {
	Box k = {0, 1e9, 1e9, -1e9, -1e9};
	for (int y = 0; y < rep.pixelsHigh; y++)
		for (int x = 0; x < rep.pixelsWide; x++) {
			const double a = rep.bitmapData[y * rep.bytesPerRow + x * 4 + 3] / 255.;
			k.sum += a;
			if (a > .06) k.x0 = MIN(k.x0, x / s), k.y0 = MIN(k.y0, y / s), k.x1 = MAX(k.x1, (x + 1) / s), k.y1 = MAX(k.y1, (y + 1) / s);
		}
	k.sum /= s * s;
	return k;
}
// Ink and the box around it, as a fraction: 0 is the same as at 2x, 1 pt of box 5%.
static double off(Box a, Box b) {
	const double e = a.sum ? fabs(b.sum / a.sum - 1) : b.sum != 0;
	double edge = 0;
	if (a.x0 <= a.x1 && b.x0 <= b.x1) edge = MAX(MAX(fabs(a.x0 - b.x0), fabs(a.y0 - b.y0)), MAX(fabs(a.x1 - b.x1), fabs(a.y1 - b.y1)));
	return MAX(e, edge / 20);
}
// Columns of a mask that differ from both sides 3 px away, which agree: AppKit
// would draw the focus ring along them.
static int seams(NSBitmapImageRep *rep) {
	int n = 0;
	for (int x = 3; x < rep.pixelsWide - 3; x++) {
		int hit = 0;
		for (int y = rep.pixelsHigh / 2 - 2; y <= rep.pixelsHigh / 2 + 2; y++) {
			const uint8_t *p = rep.bitmapData + y * rep.bytesPerRow + 3;
			const int a = p[(x - 3) * 4], m = p[x * 4], b = p[(x + 3) * 4];
			if (abs(a - b) <= 3 && abs(m - a) > 8 && abs(m - b) > 8) hit++;
		}
		n += hit == 5;
	}
	return n;
}
static int cases, worse, fixed;
static void compare(NSString *label, bool mask, bool seamless, NSBitmapImageRep *(^render)(double scale)) {
	apply(false);
	NSBitmapImageRep *one = render(1), *two = render(2), *before = render(1.5);
	apply(true);
	assert(same(one, render(1)) && same(two, render(2)));
	NSBitmapImageRep *after = render(1.5);
	const Box want = box(two, 2);
	const double b = off(want, box(before, 1.5)), a = off(want, box(after, 1.5));
	const int lines = mask && seamless ? seams(after) - MAX(seams(two), seams(before)) : 0;
	cases++, fixed += b > 0.07 && a <= 0.07;
	if (a > b + 0.03 || lines > 0) {
		worse++;
		printf("%s%s: %.1f%% off before, %.1f%% after, %d seams\n", label.UTF8String, mask ? " mask" : "", 100 * b, 100 * a, MAX(lines, 0));
	}
}
static const char *kWidgets[] = {"ButtonBevel", "ButtonBevelInset", "ButtonBevelRound", "ButtonComboBox", "ButtonComboBoxForm", "ButtonComboBoxInset", "ButtonComboBoxTextured", "ButtonComboBoxToolbar", "ButtonDisclosure", "ButtonListHeader", "ButtonPopDown", "ButtonPopDownForm", "ButtonPopDownInset", "ButtonPopDownTextured", "ButtonPopDownToolbar", "ButtonPopUp", "ButtonPopUpForm", "ButtonPopUpInset", "ButtonPopUpTextured", "ButtonPopUpToolbar", "ButtonPush", "ButtonPushScope", "ButtonPushScope2", "ButtonPushTextured", "ButtonRecessedPullDown", "ButtonRound", "ButtonRoundTextured", "ButtonRoundToolbar", "ButtonSegmented", "ButtonSegmentedInset", "ButtonSegmentedInset2", "ButtonSegmentedSCurve", "ButtonSegmentedSeparated", "ButtonSegmentedSeparatedTextured", "ButtonSegmentedSeparatedToolbar", "ButtonSegmentedSeparatedToolbarText", "ButtonSegmentedSlider", "ButtonSegmentedSliderToolbar", "ButtonSegmentedSliderToolbarText", "ButtonSegmentedSlideshow", "ButtonSegmentedSmallSquare", "ButtonSegmentedTextured", "ButtonSegmentedToolbar", "ButtonSegmentedToolbarText", "FrameSearchField", "FrameTextFieldRound", "ScrollBar"};
static void survey(void) {
	for (int kind = 0; kind < 39; kind++)
		for (NSControlSize cs = 0; cs < 4; cs++)
			for (int mask = 0; mask < 2; mask++) @autoreleasepool {
				// segmented controls (21 to 29) keep a 1 or 2 px line in their masks
				compare([NSString stringWithFormat:@"control %d size %lu", kind, (unsigned long)cs], mask, kind < 21 || kind > 29,
				        ^(double s) { return control(kind, cs, mask, s); });
			}
	for (size_t i = 0; i < sizeof(kWidgets) / sizeof(*kWidgets); i++) {
		CFStringRef *name = dlsym(RTLD_DEFAULT, [@"kCUIWidget" stringByAppendingString:@(kWidgets[i])].UTF8String);
		assert(name);
		for (int mask = 0; mask < 2; mask++)
			for (int dark = 0; dark < 2; dark++)
				for (NSString *size in @[@"regular", @"small", @"large"]) @autoreleasepool {
					NSMutableDictionary *o = [@{@"widget": (__bridge NSString *)*name, @"size": size, @"state": @"normal", @"value": @1} mutableCopy];
					if (mask) o[@"kCUIMaskOnlyKey"] = @YES;
					compare([NSString stringWithFormat:@"%s %@%s", kWidgets[i], size, dark ? " dark" : ""], mask, false,
					        ^(double s) { return widget(o, s, dark); });
				}
	}
	// The masks of the rounded, search and combo fields at many widths: no lines.
	apply(true);
	int lines = 0;
	for (int kind = 31; kind <= 33; kind++)
		for (NSControlSize cs = 0; cs < 4; cs++)
			for (width = 60; width < 300; width++) @autoreleasepool {
				lines += seams(control(kind, cs, true, 1.5)) != 0;
			}
	width = 0;
	printf("masks at 240 widths: %d with lines\n", lines);
	assert(!lines);
	printf("survey: %d cases, %d fixed, %d worse\n", cases, fixed, worse);
	assert(!worse);
}

int main(int argc, char **argv) {
	@autoreleasepool {
		[NSApplication sharedApplication];
		draw(0, 0, 1, false);
		find("/CoreUI.framework/Versions/A/CoreUI");
		int bad = 0, total = 0;
		double old = 0, new = 0;
		const double scales[] = {1, 2, 1.125, 1.2, 1.25, 4 / 3., 10 / 7., 1.5, 1.6, 1.75, 1.875};
		for (int hi = 0; hi < 2; hi++)
			for (int kind = 0; kind < (hi ? 6 : kKinds); kind++)
				for (int state = 0; state < 2; state++) {
					apply(false);
					const Ink want = ink(draw(kind, state, 2, hi), 2);
					for (size_t s = 0; s < sizeof(scales) / sizeof(*scales); s++) {
						const double scale = scales[s];
						apply(false);
						NSBitmapImageRep *before = draw(kind, state, scale, hi);
						assert(same(before, draw(kind, state, scale, hi))); // repeatable
						apply(true);
						NSBitmapImageRep *after = draw(kind, state, scale, hi);
						if (s < 2 || kind >= kField) { // whole scales and other controls: same pixels
							assert(same(before, after));
							continue;
						}
						if (kind >= kHelp) { // help button and slider thumb: closer to 2x than before
							const Ink b = ink(before, scale), a = ink(after, scale);
							if (argc > 1 || error(a, want) >= error(b, want))
								printf("%s %d at %.3f: error %.1f%% before, %.1f%% after\n", kNames[kind], state, scale, 100 * error(b, want), 100 * error(a, want));
							// (the art is nearly the right size near 2x, so a field need not get closer there)
							assert(!same(before, after) && (error(a, want) < error(b, want) || (kind >= kSearch && error(a, want) < 0.02)));
							if (kind >= kCombo) // combo box, dial, fields and buttons: drawn as at 2x, so close at every scale
								assert(error(a, want) < 0.07);
							continue;
						}
						const Ink b = ink(before, scale), a = ink(after, scale);
						const bool isBad = scale == 1.5 && error(a, want) > 0.07;
						bad += isBad;
						if (scale == 1.5) assert(error(b, want) > 0.07);
						else old += error(b, want), new += error(a, want), total++;
						if (isBad || (argc > 1 && scale == 1.5))
							printf("%s%s %d at %.3f: want %.1f pt2 %.2f %.2f, before %.1f %.2f %.2f, after %.1f %.2f %.2f%s\n",
							       hi ? "HITheme " : "", kNames[kind], state, scale, want.sum, want.x, want.y, b.sum, b.x, b.y, a.sum, a.x, a.y, isBad ? " BAD" : "");
						assert(!same(before, after));
						if (argc > 1 && scale == 1.5 && !hi) {
							NSString *dir = @(argv[1]);
							[[before representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[dir stringByAppendingFormat:@"/k%d_%d_before.png", kind, state] atomically:YES];
							[[after representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[dir stringByAppendingFormat:@"/k%d_%d_after.png", kind, state] atomically:YES];
						}
					}
				}
		// Some sizes still lose a pixel row at 1.125 or 1.333: CoreUI puts them at -1.
		printf("1.5: %d bad. Other scales: mean error %.1f%% before, %.1f%% after\n", bad, 100 * old / total, 100 * new / total);
		assert(bad == 0 && new * 3 < old);
		survey();
		puts("ok");
	}
	return 0;
}
