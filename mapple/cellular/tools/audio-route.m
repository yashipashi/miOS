#import <AVFAudio/AVFAudio.h>
#import <Foundation/Foundation.h>

int main(void) {
    @autoreleasepool {
        AVAudioSession *s=AVAudioSession.sharedInstance;
        for (NSString *category in @[AVAudioSessionCategoryPlayback,AVAudioSessionCategoryPlayAndRecord]) {
            NSError *error=nil;
            BOOL duplex=[category isEqualToString:AVAudioSessionCategoryPlayAndRecord];
            if (![s setCategory:category mode:(duplex?AVAudioSessionModeVoiceChat:AVAudioSessionModeDefault)
                        options:0 error:&error] || ![s setActive:YES error:&error]) {
                fprintf(stderr,"%s activation failed: %s (%ld)\n",category.UTF8String,error.domain.UTF8String,(long)error.code);
                continue;
            }
            AVAudioSessionRouteDescription *route=s.currentRoute;
            fprintf(stderr,"%s active: %lu inputs, %lu outputs, %lu selectable inputs\n",category.UTF8String,
                    (unsigned long)route.inputs.count,(unsigned long)route.outputs.count,(unsigned long)s.availableInputs.count);
            for (AVAudioSessionPortDescription *port in route.outputs) fprintf(stderr,"output %s\n",port.portType.UTF8String);
            for (AVAudioSessionPortDescription *port in route.inputs) fprintf(stderr,"input %s\n",port.portType.UTF8String);
            [s setActive:NO error:nil];
        }
    }
}
