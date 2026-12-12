#import <UIKit/UIKit.h>
#import <Foundation/Foundation.h>
#import <stdint.h>
#import <string.h>
#import "jyt_native_capabilities.h"

/* The Hey functions are called through the boxed export ABI under the symbols the build published in its
 * exports file (ledger L-CLI-24): every argument is a JytValue the caller makes, keeps and releases, and every
 * result is a new JytValue the caller owns. A String crosses as its bytes and stored byte length, never as a
 * NUL-terminated C string. The build substitutes the two symbols from that file. */
typedef struct JytValue JytValue;
extern void jyt_runtime_init(void);
extern JytValue *jyt_llvm_int_value(int64_t value);
extern long jyt_llvm_value_to_i64(JytValue *value);
extern const char *jyt_host_string_view(JytValue *value, size_t *length);
extern void jyt_llvm_release_value_ptr(JytValue *value);
extern JytValue *JYT_MANIFEST_SYMBOL(void);
extern JytValue *JYT_ACTION_SYMBOL(JytValue *action_id);

static NSData *JytManifestJson(void) {
  JytValue *result = JYT_MANIFEST_SYMBOL();
  size_t length = 0;
  const char *bytes = jyt_host_string_view(result, &length);
  NSData *data = bytes ? [NSData dataWithBytes:bytes length:length] : [NSData data];
  jyt_llvm_release_value_ptr(result);
  return data;
}

static int64_t JytActionCode(int64_t action) {
  JytValue *argument = jyt_llvm_int_value(action);
  JytValue *result = JYT_ACTION_SYMBOL(argument);
  int64_t code = (int64_t)jyt_llvm_value_to_i64(result);
  jyt_llvm_release_value_ptr(result);
  jyt_llvm_release_value_ptr(argument);
  return code;
}

static NSDictionary *JytDictionary(id value) {
  return [value isKindOfClass:[NSDictionary class]] ? value : @{};
}

static NSArray *JytArray(id value) {
  return [value isKindOfClass:[NSArray class]] ? value : @[];
}

static NSString *JytString(id value, NSString *fallback) {
  return [value isKindOfClass:[NSString class]] ? value : fallback;
}

static NSInteger JytInteger(id value, NSInteger fallback) {
  return [value respondsToSelector:@selector(integerValue)] ? [value integerValue] : fallback;
}

@interface JytNativeScreenController : UITableViewController <UITextFieldDelegate>
@property(nonatomic, strong) NSDictionary *manifest;
@property(nonatomic, strong) NSDictionary *screen;
@property(nonatomic, strong) NSMutableDictionary<NSString *, NSString *> *fieldValues;
@end

@implementation JytNativeScreenController

- (instancetype)initWithManifest:(NSDictionary *)manifest screen:(NSDictionary *)screen {
  self = [super initWithStyle:UITableViewStyleInsetGrouped];
  if (self) {
    _manifest = manifest;
    _screen = screen;
    _fieldValues = [NSMutableDictionary dictionary];
  }
  return self;
}

- (NSDictionary *)screenForIdentifier:(NSString *)identifier {
  for (id candidate in JytArray(self.manifest[@"screens"])) {
    NSDictionary *screen = JytDictionary(candidate);
    if ([JytString(screen[@"id"], @"") isEqualToString:identifier]) return screen;
  }
  return @{};
}

- (NSArray *)items { return JytArray(self.screen[@"items"]); }
- (NSArray *)fields { return JytArray(self.screen[@"fields"]); }
- (NSString *)screenType { return JytString(self.screen[@"type"], @"list"); }

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];
  self.title = JytString(self.screen[@"title"], JytString(self.manifest[@"title"], @"Hey Native"));
  self.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeAutomatic;
  [self.tableView registerClass:[UITableViewCell class] forCellReuseIdentifier:@"JytNativeCell"];

  NSDictionary *navigation = JytDictionary(self.screen[@"navigation"]);
  NSDictionary *right = JytDictionary(navigation[@"right"]);
  if (right.count > 0) {
    UIBarButtonItem *button = [[UIBarButtonItem alloc]
      initWithTitle:JytString(right[@"title"], @"Action")
      style:UIBarButtonItemStylePlain
      target:self
      action:@selector(runNavigationAction)];
    button.accessibilityIdentifier = JytString(right[@"id"], @"native-navigation-action");
    self.navigationItem.rightBarButtonItem = button;
  }
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tableView {
  (void)tableView;
  if ([[self screenType] isEqualToString:@"form"] && JytDictionary(self.screen[@"primary"]).count > 0) return 2;
  return 1;
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
  (void)tableView;
  if ([[self screenType] isEqualToString:@"form"]) {
    if (section == 0) return self.fields.count;
    return 1;
  }
  return self.items.count;
}

- (NSString *)tableView:(UITableView *)tableView titleForHeaderInSection:(NSInteger)section {
  (void)tableView;
  if (section != 0) return nil;
  return JytString(self.screen[@"header"], nil);
}

- (NSString *)tableView:(UITableView *)tableView titleForFooterInSection:(NSInteger)section {
  (void)tableView;
  if (section != 0) return nil;
  return JytString(self.screen[@"footer"], nil);
}

- (UITableViewCell *)listCellForTableView:(UITableView *)tableView indexPath:(NSIndexPath *)indexPath {
  UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"JytNativeListCell"];
  if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"JytNativeListCell"];
  NSDictionary *item = JytDictionary(self.items[indexPath.row]);
  cell.textLabel.text = JytString(item[@"title"], @"");
  cell.detailTextLabel.text = JytString(item[@"subtitle"], @"");
  cell.imageView.image = [UIImage systemImageNamed:JytString(item[@"system_image"], @"lock.shield")];
  cell.accessibilityIdentifier = JytString(item[@"id"], [NSString stringWithFormat:@"native-item-%ld", (long)indexPath.row]);
  NSString *destination = JytString(item[@"destination"], @"");
  cell.accessoryType = destination.length > 0 ? UITableViewCellAccessoryDisclosureIndicator : UITableViewCellAccessoryNone;
  return cell;
}

- (UITableViewCell *)formCellForTableView:(UITableView *)tableView indexPath:(NSIndexPath *)indexPath {
  UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"JytNativeFormCell"];
  if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"JytNativeFormCell"];
  for (UIView *view in cell.contentView.subviews) [view removeFromSuperview];

  NSDictionary *field = JytDictionary(self.fields[indexPath.row]);
  NSString *fieldID = JytString(field[@"id"], [NSString stringWithFormat:@"field-%ld", (long)indexPath.row]);
  UILabel *label = [[UILabel alloc] init];
  label.translatesAutoresizingMaskIntoConstraints = NO;
  label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
  label.textColor = [UIColor secondaryLabelColor];
  label.text = JytString(field[@"label"], fieldID);

  UITextField *input = [[UITextField alloc] init];
  input.translatesAutoresizingMaskIntoConstraints = NO;
  input.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
  input.placeholder = JytString(field[@"placeholder"], @"");
  input.text = self.fieldValues[fieldID] ?: JytString(field[@"value"], @"");
  input.secureTextEntry = [JytString(field[@"kind"], @"text") isEqualToString:@"secure"];
  input.textContentType = input.secureTextEntry ? UITextContentTypePassword : nil;
  input.autocorrectionType = UITextAutocorrectionTypeNo;
  input.autocapitalizationType = UITextAutocapitalizationTypeNone;
  input.accessibilityIdentifier = fieldID;
  input.delegate = self;
  input.tag = indexPath.row + 1;
  [input addTarget:self action:@selector(fieldChanged:) forControlEvents:UIControlEventEditingChanged];

  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[label, input]];
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  stack.axis = UILayoutConstraintAxisVertical;
  stack.spacing = 4.0;
  [cell.contentView addSubview:stack];
  [NSLayoutConstraint activateConstraints:@[
    [stack.leadingAnchor constraintEqualToAnchor:cell.contentView.layoutMarginsGuide.leadingAnchor],
    [stack.trailingAnchor constraintEqualToAnchor:cell.contentView.layoutMarginsGuide.trailingAnchor],
    [stack.topAnchor constraintEqualToAnchor:cell.contentView.topAnchor constant:10.0],
    [stack.bottomAnchor constraintEqualToAnchor:cell.contentView.bottomAnchor constant:-10.0],
    [input.heightAnchor constraintGreaterThanOrEqualToConstant:32.0]
  ]];
  cell.selectionStyle = UITableViewCellSelectionStyleNone;
  return cell;
}

- (UITableViewCell *)primaryCellForTableView:(UITableView *)tableView {
  UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"JytNativePrimaryCell"];
  if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"JytNativePrimaryCell"];
  NSDictionary *primary = JytDictionary(self.screen[@"primary"]);
  cell.textLabel.text = JytString(primary[@"title"], @"Continue");
  cell.textLabel.textAlignment = NSTextAlignmentCenter;
  cell.textLabel.textColor = self.view.tintColor;
  cell.textLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
  cell.accessibilityIdentifier = JytString(primary[@"id"], @"native-primary-action");
  return cell;
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
  if ([[self screenType] isEqualToString:@"form"]) {
    return indexPath.section == 0 ? [self formCellForTableView:tableView indexPath:indexPath] : [self primaryCellForTableView:tableView];
  }
  return [self listCellForTableView:tableView indexPath:indexPath];
}

- (void)fieldChanged:(UITextField *)field {
  NSInteger index = field.tag - 1;
  if (index < 0 || index >= (NSInteger)self.fields.count) return;
  NSString *fieldID = JytString(JytDictionary(self.fields[index])[@"id"], [NSString stringWithFormat:@"field-%ld", (long)index]);
  self.fieldValues[fieldID] = field.text ?: @"";
}

- (void)runNavigationAction {
  NSDictionary *right = JytDictionary(JytDictionary(self.screen[@"navigation"])[@"right"]);
  [self performAction:JytInteger(right[@"action"], 0) title:JytString(right[@"title"], @"Action")];
}

- (void)showCapabilityResult:(BOOL)ok title:(NSString *)title message:(NSString *)message {
  UIAlertController *alert = [UIAlertController alertControllerWithTitle:(ok ? title : @"VSS action failed") message:message preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)performAction:(NSInteger)action title:(NSString *)title {
  int64_t result = JytActionCode((int64_t)action);
  JytNativeCapabilityCompletion completion = ^(BOOL ok, NSString *message) {
    [self showCapabilityResult:ok title:title message:message];
  };
  if (result == 6101) {
    NSString *service = JytString(self.manifest[@"keychain_service"], @"com.hey-lang.native-app");
    JytNativeEnsureDeviceSecret(service, @"device-master-secret", completion);
    return;
  }
  if (result == 6102) {
    JytNativeCheckHTTPSHealth(JytString(self.manifest[@"sync_base_url"], @""), completion);
    return;
  }
  if (result == 6103) {
    JytNativePrepareProtectedStorage(JytString(self.manifest[@"storage_directory"], @"JytNative"), completion);
    return;
  }
  NSString *message = [NSString stringWithFormat:@"UIKit invoked native Hey. action=%ld result=%lld", (long)action, result];
  [self showCapabilityResult:YES title:title message:message];
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  if ([[self screenType] isEqualToString:@"form"]) {
    if (indexPath.section == 1) {
      NSDictionary *primary = JytDictionary(self.screen[@"primary"]);
      [self performAction:JytInteger(primary[@"action"], 0) title:JytString(primary[@"title"], @"Continue")];
    }
    return;
  }
  NSDictionary *item = JytDictionary(self.items[indexPath.row]);
  NSString *destination = JytString(item[@"destination"], @"");
  if (destination.length > 0) {
    NSDictionary *screen = [self screenForIdentifier:destination];
    if (screen.count > 0) {
      JytNativeScreenController *controller = [[JytNativeScreenController alloc] initWithManifest:self.manifest screen:screen];
      [self.navigationController pushViewController:controller animated:YES];
      return;
    }
  }
  NSInteger action = JytInteger(item[@"action"], 0);
  if (action != 0) [self performAction:action title:JytString(item[@"title"], @"Action")];
}
@end

@interface JytNativeAppDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation JytNativeAppDelegate
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options {
  (void)application; (void)options;
  NSData *data = JytManifestJson();
  NSError *error = nil;
  NSDictionary *manifest = [NSJSONSerialization JSONObjectWithData:data options:0 error:&error];
  if (![manifest isKindOfClass:[NSDictionary class]]) manifest = @{};
  NSArray *screens = JytArray(manifest[@"screens"]);
  NSDictionary *first = screens.count > 0 ? JytDictionary(screens[0]) : @{ @"title": JytString(manifest[@"title"], @"Hey Native"), @"type": @"list", @"items": @[] };

  self.window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
  JytNativeScreenController *root = [[JytNativeScreenController alloc] initWithManifest:manifest screen:first];
  UINavigationController *navigation = [[UINavigationController alloc] initWithRootViewController:root];
  navigation.navigationBar.prefersLargeTitles = YES;
  self.window.rootViewController = navigation;
  [self.window makeKeyAndVisible];
  NSLog(@"JYT_IOS_NATIVE_VIEW_STACK_READY screens=%lu action=%lld", (unsigned long)screens.count, JytActionCode(1));
  return YES;
}
@end

int main(int argc, char *argv[]) {
  jyt_runtime_init();
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([JytNativeAppDelegate class]));
  }
}
