#import <Foundation/Foundation.h>
#import <sqlite3.h>
#import <unistd.h>

@interface NSObject (OpenBrowser)
+ (id)defaultWorkspace;
- (BOOL)openURL:(NSURL *)url;
@end

static BOOL visit(double after, BOOL report)
{
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    const char *path="/private/var/mobile/Library/Safari/History.db";
    const char *sql="SELECT v.title, v.load_successful, v.visit_time FROM history_visits v JOIN history_items i ON i.id=v.history_item WHERE i.url IN ('https://www.macrumors.com/','https://macrumors.com/','http://macrumors.com/','http://www.macrumors.com/') AND v.visit_time>=?1 ORDER BY v.visit_time DESC LIMIT 1";
    BOOL valid=NO;
    if (sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK &&
        sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK) {
        sqlite3_bind_double(q,1,after);
        if (sqlite3_step(q)==SQLITE_ROW) {
            const char *title=(const char *)sqlite3_column_text(q,0);
            BOOL ok=sqlite3_column_int(q,1)!=0;
            valid=ok && title && strstr(title,"MacRumors");
            if (report || valid) fprintf(stderr,"Safari visit %.0fs ago, successful %d, title %s\n",
                CFAbsoluteTimeGetCurrent()-sqlite3_column_double(q,2),ok,title?:"(none)");
        } else if(report) fprintf(stderr,"No matching homepage visit in Safari history\n");
    }
    sqlite3_finalize(q);
    sqlite3_close(db);
    return valid;
}

int main(int argc,char **argv) { @autoreleasepool {
    visit(0,YES);
    if(argc>1 && !strcmp(argv[1],"inspect")) return 0;
    double now=CFAbsoluteTimeGetCurrent();
    NSString *target=argc>1 && !strcmp(argv[1],"www")?@"https://www.macrumors.com/":@"https://macrumors.com/";
    id ws=[NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
    if (![ws respondsToSelector:@selector(openURL:)] || ![ws openURL:[NSURL URLWithString:target]]) return 2;
    fprintf(stderr,"Opened %s in Safari\n",target.UTF8String);
    for(int i=0;i<40;i++){if(visit(now,NO)) return 0; sleep(2);}
    visit(now,YES);
    return 1;
} }
