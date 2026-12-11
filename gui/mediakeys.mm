#include "mediakeys.hpp"

#include "studio.hpp"

#include <QPointer>

#import <MediaPlayer/MediaPlayer.h>

namespace audioroll::gui {

void installMediaKeys(Studio* studio) {
    const QPointer<Studio> target(studio);
    const auto handle = [target](MPRemoteCommand* command, void (Studio::*action)()) {
        [command addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent*) {
            if (!target || !target->canPlay()) return MPRemoteCommandHandlerStatusNoActionableNowPlayingItem;
            QMetaObject::invokeMethod(target.data(), action, Qt::QueuedConnection);
            return MPRemoteCommandHandlerStatusSuccess;
        }];
    };
    MPRemoteCommandCenter* commands = [MPRemoteCommandCenter sharedCommandCenter];
    handle(commands.playCommand, &Studio::play);
    handle(commands.pauseCommand, &Studio::pause);
    handle(commands.togglePlayPauseCommand, &Studio::togglePlay);

    // macOS sends those commands to the app it considers "now playing", so say what is playing and whether it is.
    const auto publish = [target] {
        if (!target) return;
        MPNowPlayingInfoCenter* center = [MPNowPlayingInfoCenter defaultCenter];
        if (!target->canPlay()) {
            center.nowPlayingInfo = nil;
            center.playbackState = MPNowPlayingPlaybackStateStopped;
            return;
        }
        center.nowPlayingInfo = @{
            MPMediaItemPropertyTitle: target->currentName().toNSString(),
            MPNowPlayingInfoPropertyPlaybackRate: @(target->playing() ? 1.0 : 0.0),
        };
        center.playbackState = target->playing() ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    };
    QObject::connect(studio, &Studio::playingChanged, studio, publish);
    QObject::connect(studio, &Studio::currentChanged, studio, publish);
}

}
