class Clearly < Formula
  desc "Virtual microphone for macOS that passes only your voice"
  homepage "https://github.com/mgilangjanuar/clearly"
  url "https://github.com/mgilangjanuar/clearly/archive/refs/tags/v0.1.0.tar.gz"
  sha256 "0000000000000000000000000000000000000000000000000000000000000000"
  license "CC-BY-NC-SA-4.0"
  head "https://github.com/mgilangjanuar/clearly.git", branch: "main"

  depends_on macos: :ventura

  def install
    system "make", "cli", "driver", "app", "CC=#{ENV.cc}"
    bin.install "build/clearly"
    prefix.install "build/ClearlyMic.driver", "build/Clearly.app"
  end

  def caveats
    <<~EOS
      Install the audio driver (restarts Core Audio; don't do it during a call):
        sudo cp -R #{opt_prefix}/ClearlyMic.driver /Library/Audio/Plug-Ins/HAL/
        sudo killall coreaudiod

      Menu bar app:
        open #{opt_prefix}/Clearly.app
      or copy it to /Applications:
        cp -R #{opt_prefix}/Clearly.app /Applications/

      Then enroll your voice and pick "Clearly Microphone" in your meeting app:
        clearly enroll --name me

      Uninstall the driver before `brew uninstall clearly`:
        sudo rm -rf /Library/Audio/Plug-Ins/HAL/ClearlyMic.driver && sudo killall coreaudiod
    EOS
  end

  test do
    assert_match "usage", shell_output("#{bin}/clearly help 2>&1")
  end
end
