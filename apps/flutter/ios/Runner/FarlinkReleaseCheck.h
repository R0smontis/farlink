#import <Foundation/Foundation.h>

// GitHub distributes an unsigned IPA. Only offer its release page.
@interface FarlinkReleaseCheck : NSObject
+ (void)checkVersion:(NSString *)version completion:(void (^)(NSDictionary *))completion;
@end
