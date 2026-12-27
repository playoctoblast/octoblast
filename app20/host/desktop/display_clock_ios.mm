// app20/host/desktop/display_clock_ios.mm -- see display_clock.h: the refresh from CADisplayLink on the main run loop, which SDL runs. Metal
// always waits for the refresh here, today too; the aim only makes that wait short and even. Built only so far, not measured.
#include "host/desktop/display_clock.h"

#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <algorithm>

#include "session/xd_lock.h"

@interface OctoRefresh : NSObject
- (void)refresh:(CADisplayLink*)l;
@end
@implementation OctoRefresh
- (void)refresh:(CADisplayLink*)l {
  blt2::session::xd::g_hub.refresh(blt2::session::xd::now_s() + l.targetTimestamp - CACurrentMediaTime());
}
@end

namespace blt2::host {

double DisplayClock::frame(const Frame& f) {
  if (link_ == nullptr) {
    CADisplayLink* l = [CADisplayLink displayLinkWithTarget:[[OctoRefresh alloc] init] selector:@selector(refresh:)];   // the link keeps its target
    [l addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    link_ = const_cast<void*>(CFBridgingRetain(l));
  }
  return std::max(0.0, f.gpu_s);
}

void DisplayClock::stop() {
  if (link_ == nullptr) return;
  CADisplayLink* l = CFBridgingRelease(link_);
  [l invalidate];
  link_ = nullptr;
  session::xd::g_hub.display_changed();
}

}  // namespace blt2::host
