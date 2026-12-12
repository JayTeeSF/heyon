#import "hey_native_capabilities.h"
#import <Security/Security.h>

static void HeyComplete(HeyNativeCapabilityCompletion completion, BOOL ok, NSString *message) {
  dispatch_async(dispatch_get_main_queue(), ^{ if (completion) completion(ok, message); });
}

void HeyNativeEnsureDeviceSecret(NSString *service, NSString *account, HeyNativeCapabilityCompletion completion) {
  NSDictionary *query = @{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: service,
    (__bridge id)kSecAttrAccount: account,
    (__bridge id)kSecReturnData: @YES,
    (__bridge id)kSecMatchLimit: (__bridge id)kSecMatchLimitOne
  };
  CFTypeRef existing = NULL;
  OSStatus found = SecItemCopyMatching((__bridge CFDictionaryRef)query, &existing);
  if (found == errSecSuccess) {
    if (existing) CFRelease(existing);
    HeyComplete(completion, YES, @"Device secret is available in Keychain.");
    return;
  }
  if (found != errSecItemNotFound) {
    HeyComplete(completion, NO, [NSString stringWithFormat:@"Keychain lookup failed (%d).", (int)found]);
    return;
  }

  uint8_t bytes[32];
  OSStatus randomStatus = SecRandomCopyBytes(kSecRandomDefault, sizeof(bytes), bytes);
  if (randomStatus != errSecSuccess) {
    HeyComplete(completion, NO, [NSString stringWithFormat:@"Secure random generation failed (%d).", (int)randomStatus]);
    return;
  }
  NSData *secret = [NSData dataWithBytes:bytes length:sizeof(bytes)];
  NSDictionary *add = @{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: service,
    (__bridge id)kSecAttrAccount: account,
    (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
    (__bridge id)kSecValueData: secret
  };
  OSStatus added = SecItemAdd((__bridge CFDictionaryRef)add, NULL);
  if (added == errSecSuccess || added == errSecDuplicateItem) {
    HeyComplete(completion, YES, @"Created a device-only Keychain secret.");
  } else {
    HeyComplete(completion, NO, [NSString stringWithFormat:@"Keychain write failed (%d).", (int)added]);
  }
}

void HeyNativePrepareProtectedStorage(NSString *directoryName, HeyNativeCapabilityCompletion completion) {
  NSURL *applicationSupport = [[[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask] firstObject];
  NSURL *directory = [applicationSupport URLByAppendingPathComponent:directoryName isDirectory:YES];
  NSError *error = nil;
  if (![[NSFileManager defaultManager] createDirectoryAtURL:directory withIntermediateDirectories:YES attributes:@{NSFileProtectionKey: NSFileProtectionComplete} error:&error]) {
    HeyComplete(completion, NO, error.localizedDescription ?: @"Could not create protected storage.");
    return;
  }
  BOOL excluded = [directory setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:&error];
  if (!excluded) {
    HeyComplete(completion, NO, error.localizedDescription ?: @"Could not exclude protected storage from backup.");
    return;
  }
  HeyComplete(completion, YES, @"Protected local storage is ready.");
}

void HeyNativeCheckHTTPSHealth(NSString *baseURL, HeyNativeCapabilityCompletion completion) {
  NSURL *base = [NSURL URLWithString:baseURL ?: @""];
  BOOL loopback = [base.host isEqualToString:@"127.0.0.1"] || [base.host isEqualToString:@"localhost"] || [base.host isEqualToString:@"::1"];
  if (!base || (![[base.scheme lowercaseString] isEqualToString:@"https"] && !loopback)) {
    HeyComplete(completion, NO, @"VSS synchronization requires HTTPS outside loopback development.");
    return;
  }
  NSURL *health = [base URLByAppendingPathComponent:@"health"];
  NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:health cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:15.0];
  request.HTTPMethod = @"GET";
  [[[NSURLSession sharedSession] dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
    if (error) {
      HeyComplete(completion, NO, error.localizedDescription ?: @"VSS health request failed.");
      return;
    }
    NSInteger status = [(NSHTTPURLResponse *)response statusCode];
    if (status < 200 || status >= 300) {
      HeyComplete(completion, NO, [NSString stringWithFormat:@"VSS health returned HTTP %ld.", (long)status]);
      return;
    }
    NSError *jsonError = nil;
    NSDictionary *json = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:&jsonError] : nil;
    if (![json isKindOfClass:[NSDictionary class]] || ![json[@"ok"] boolValue] || [json[@"plaintext_access"] boolValue] || [json[@"key_access"] boolValue]) {
      HeyComplete(completion, NO, @"VSS server did not return a ciphertext-only health receipt.");
      return;
    }
    HeyComplete(completion, YES, @"Blind-sync server is healthy and reports no plaintext or key access.");
  }] resume];
}
