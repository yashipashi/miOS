#import <Foundation/Foundation.h>
#import <sqlite3.h>
#import <unistd.h>

@interface NSObject (SafariOpen)
+ (id)defaultWorkspace;
- (BOOL)openURL:(NSURL *)url;
@end

static BOOL recorded(sqlite3 *db, NSString *url, double began) {
    sqlite3_stmt *query=NULL;
    const char *sql="SELECT v.title,v.load_successful FROM history_items AS i JOIN history_visits AS v ON v.history_item=i.id WHERE (i.url=?1 OR i.url='https://example.org/') AND v.visit_time>=?2 ORDER BY v.visit_time DESC LIMIT 1";
    if (sqlite3_prepare_v2(db,sql,-1,&query,NULL)!=SQLITE_OK) return NO;
    sqlite3_bind_text(query,1,url.UTF8String,-1,SQLITE_TRANSIENT);
    sqlite3_bind_double(query,2,began);
    BOOL found=NO;
    if (sqlite3_step(query)==SQLITE_ROW && sqlite3_column_type(query,0)==SQLITE_TEXT) {
        found=sqlite3_column_int(query,1) && !strcmp((const char *)sqlite3_column_text(query,0),"Example Domain");
    }
    sqlite3_finalize(query);
    return found;
}

int main(void) {
    @autoreleasepool {
        double began=CFAbsoluteTimeGetCurrent();
        NSString *url=[@"https://example.org/?mapple-check=" stringByAppendingString:NSUUID.UUID.UUIDString];
        id ws=[NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
        if (![ws respondsToSelector:@selector(openURL:)] || ![ws openURL:[NSURL URLWithString:url]]) return 2;
        fprintf(stderr,"requested a new test page in Safari\n");
        const char *dbpath="/private/var/mobile/Library/Safari/History.db";
        for (unsigned i=0;i<30;i++) {
            sqlite3 *db=NULL;
            int err=sqlite3_open_v2(dbpath,&db,SQLITE_OPEN_READONLY,NULL);
            BOOL found=err==SQLITE_OK && recorded(db,url,began);
            sqlite3_close(db);
            if(found) { fprintf(stderr,"Safari recorded a successful load and the page title for this test URL\n");return 0; }
            if(!i && err) fprintf(stderr,"Safari history open status %d\n",err);
            sleep(3);
        }
        fprintf(stderr,"no successful Safari navigation recorded for this test URL within 90 seconds\n");
        return 1;
    }
}
