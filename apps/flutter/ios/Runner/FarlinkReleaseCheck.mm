#import "FarlinkReleaseCheck.h"

#include "github_release_page.h"

namespace {
using namespace crossdesk::updates::catalog;

NSString *const kWeb = @"https://github.com/R0smontis/farlink/releases";
NSString *const kApi = @"https://api.github.com/repos/R0smontis/farlink/releases?per_page=20";

std::string Text(id value) {
  return [value isKindOfClass:NSString.class] ? [value UTF8String] : "";
}

std::string IpaName(const std::string& tag) {
  return "farlink-ios-arm64-unsigned-" + tag.substr(tag.front() == 'v' ? 1 : 0) + ".ipa";
}

std::string_view Bytes(NSData *data) {
  return {static_cast<const char *>(data.bytes), data.length};
}

bool HasIpa(std::string_view html, const std::string& tag) {
  const auto expected = std::string(kReleaseDownloadPath) + tag + "/" + IpaName(tag);
  size_t cursor = 0;
  while (const auto link = NextOpeningElement(html, "a", cursor)) {
    const auto href = QuotedAttribute(*link, "href");
    if (href && MatchesGitHubPath(*href, expected)) return true;
  }
  return false;
}
}  // namespace

@implementation FarlinkReleaseCheck {
  NSURLSession *_session;
  void (^_completion)(NSDictionary *);
  std::string _version;
  bool _beta;
  crossdesk::updates::catalog::Tags _releases;
}

+ (void)checkVersion:(NSString *)version completion:(void (^)(NSDictionary *))completion {
  FarlinkReleaseCheck *check = [self new];
  check->_version = Text(version);
  crossdesk::updates::catalog::Version local;
  if (!ParseVersion(check->_version, local)) {
    completion(@{@"status": @"failed"});
    return;
  }
  check->_beta = !local.prerelease.empty();
  check->_completion = [completion copy];
  NSURLSessionConfiguration *config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
  config.timeoutIntervalForResource = 3;
  config.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
  check->_session = [NSURLSession sessionWithConfiguration:config];
  [check page:1];
}

- (void)read:(NSString *)address then:(void (^)(NSData *))callback {
  NSURL *url = [NSURL URLWithString:address];
  [[_session dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
    BOOL ok = !error && [response isKindOfClass:NSHTTPURLResponse.class] &&
        [(NSHTTPURLResponse *)response statusCode] == 200 && [response.URL isEqual:url] &&
        data.length > 0 && data.length <= 5 * 1024 * 1024;
    callback(ok ? data : nil);
  }] resume];
}

- (void)finish:(NSDictionary *)response {
  [_session finishTasksAndInvalidate];
  dispatch_async(dispatch_get_main_queue(), ^{ self->_completion(response); });
}

- (void)offer:(const std::string&)tag {
  NSString *name = [NSString stringWithUTF8String:tag.c_str()];
  [self finish:@{@"status": @"available", @"tag": name,
                 @"releaseUrl": [kWeb stringByAppendingFormat:@"/tag/%@", name]}];
}

- (void)page:(int)page {
  NSString *url = page == 1 ? kWeb : [kWeb stringByAppendingString:@"?page=2"];
  [self read:url then:^(NSData *data) {
    using namespace crossdesk::updates::catalog;
    if (!data || !ReadReleasePage(Bytes(data), self->_releases)) { [self api]; return; }
    if (page == 1 && HasNextPage(Bytes(data), page)) { [self page:2]; return; }
    auto selection = SelectUpdates(self->_version, self->_beta, self->_releases);
    if (selection.updates.empty()) {
      if (selection.missing_dates) [self api];
      else [self finish:@{@"status": @"current"}];
      return;
    }
    self->_releases = std::move(selection.updates);
    [self assets:0];
  }];
}

- (void)assets:(size_t)index {
  if (index >= _releases.size() || index >= 3) { [self api]; return; }
  NSString *url = [kWeb stringByAppendingFormat:@"/expanded_assets/%s", _releases[index].tag.c_str()];
  [self read:url then:^(NSData *data) {
    const auto& tag = self->_releases[index].tag;
    if (!data) [self api];
    else if (HasIpa(Bytes(data), tag)) [self offer:tag];
    else [self assets:index + 1];
  }];
}

- (void)api {
  [self read:kApi then:^(NSData *data) {
    using namespace crossdesk::updates::catalog;
    NSArray *rows = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if (![rows isKindOfClass:NSArray.class]) { [self finish:@{@"status": @"failed"}]; return; }
    Tags releases;
    for (NSUInteger i = 0; i < rows.count; ++i) {
      NSDictionary *row = rows[i];
      if (![row isKindOfClass:NSDictionary.class] || ![row[@"draft"] isEqual:@NO] ||
          ![row[@"prerelease"] isKindOfClass:NSNumber.class]) continue;
      const auto tag = Text(row[@"tag_name"]);
      if (!IsValidVersion(tag) || Text(row[@"html_url"]) !=
          std::string(kGitHubOrigin) + std::string(kReleasePagePath) + tag) continue;
      releases.push_back({tag, bool([row[@"prerelease"] boolValue]),
                          PublicationTime(Text(row[@"published_at"])), i});
    }
    const auto selection = SelectUpdates(self->_version, self->_beta, releases);
    for (const auto& candidate : selection.updates) {
      NSArray *assets = rows[candidate.source_index][@"assets"];
      if (![assets isKindOfClass:NSArray.class]) continue;
      for (NSDictionary *asset in assets) {
        if ([asset isKindOfClass:NSDictionary.class] && Text(asset[@"name"]) == IpaName(candidate.tag)) {
          [self offer:candidate.tag];
          return;
        }
      }
    }
    [self finish:@{@"status": @"current"}];
  }];
}
@end
