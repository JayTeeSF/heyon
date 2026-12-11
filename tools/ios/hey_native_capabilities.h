#import <Foundation/Foundation.h>

typedef void (^HeyNativeCapabilityCompletion)(BOOL ok, NSString *message);

void HeyNativeEnsureDeviceSecret(NSString *service, NSString *account, HeyNativeCapabilityCompletion completion);
void HeyNativePrepareProtectedStorage(NSString *directoryName, HeyNativeCapabilityCompletion completion);
void HeyNativeCheckHTTPSHealth(NSString *baseURL, HeyNativeCapabilityCompletion completion);
