#import <Foundation/Foundation.h>

typedef void (^JytNativeCapabilityCompletion)(BOOL ok, NSString *message);

void JytNativeEnsureDeviceSecret(NSString *service, NSString *account, JytNativeCapabilityCompletion completion);
void JytNativePrepareProtectedStorage(NSString *directoryName, JytNativeCapabilityCompletion completion);
void JytNativeCheckHTTPSHealth(NSString *baseURL, JytNativeCapabilityCompletion completion);
