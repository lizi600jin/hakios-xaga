#import "HakiOSDisplayHzController.h"
#include <sys/sysctl.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
static const uint32_t kRates[4] = { 60, 90, 120, 144 };

@interface HakiOSDisplayHzController () <UITableViewDataSource, UITableViewDelegate>
@property (nonatomic, strong) UITableView *tv;
@property (nonatomic, assign) uint32_t activeHz;
@end

@implementation HakiOSDisplayHzController
- (uint32_t)queryActiveHz {
    uint32_t hz = 60; size_t len = sizeof(hz);
    if (sysctlbyname("kern.hakios.display_hz", &hz, &len, NULL, 0) != 0) {
        NSString *s = [NSString stringWithContentsOfFile:@"/private/var/hakios/display_hz" encoding:NSUTF8StringEncoding error:nil];
        if (s.integerValue >= 60) hz = (uint32_t)s.integerValue;
    }
    return hz;
}
- (void)applyHz:(uint32_t)hz {
    char b[16]; snprintf(b, sizeof(b), "%u", hz);
    char *av[] = {"/private/var/hakios/hakios_hz_helper", "set", b, NULL};
    pid_t p = 0;
    if (posix_spawn(&p, av[0], NULL, NULL, av, environ) == 0) { int st = 0; (void)waitpid(p, &st, 0); }
    self.activeHz = [self queryActiveHz];
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"屏幕刷新率";
    self.view.backgroundColor = [UIColor systemGroupedBackgroundColor];
    self.activeHz = [self queryActiveHz];
    UITableView *tv = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStyleInsetGrouped];
    tv.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    tv.dataSource = self; tv.delegate = self;
    [self.view addSubview:tv];
    self.tv = tv;
}
- (void)viewWillAppear:(BOOL)a { [super viewWillAppear:a]; self.activeHz = [self queryActiveHz]; [self.tv reloadData]; }
- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { return 1; }
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { return 4; }
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)s { return @"xaga CSOT 144 Hz 面板"; }
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    return [NSString stringWithFormat:@"当前生效：%u Hz（实时写入 kern.hakios.display_hz 并持久化；已关闭温控降刷新率）", self.activeHz];
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)ip {
    UITableViewCell *c = [t dequeueReusableCellWithIdentifier:@"HzCell"];
    if (!c) c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"HzCell"];
    NSArray *ts = @[@"60 Hz", @"90 Hz", @"120 Hz", @"144 Hz"];
    NSArray *ss = @[@"标准省电（LK 默认）", @"纯 VFP 流畅切换", @"高刷模式（实验）", @"极限满血（实验）"];
    c.textLabel.text = ts[ip.row];
    c.detailTextLabel.text = ss[ip.row];
    c.detailTextLabel.textColor = [UIColor secondaryLabelColor];
    c.accessoryType = (self.activeHz == kRates[ip.row]) ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    return c;
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)ip {
    [t deselectRowAtIndexPath:ip animated:YES];
    [self applyHz:kRates[ip.row]];
    [t reloadData];
}
@end
