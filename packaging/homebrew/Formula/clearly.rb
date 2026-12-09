class Clearly < Formula
  desc "Virtual microphone for macOS that passes only the voice nearest the mic"
  homepage "https://github.com/mgilangjanuar/clearly"
  url "https://github.com/mgilangjanuar/clearly/archive/refs/tags/v0.1.0.tar.gz"
  sha256 "30ea0960b6a0aca1d1f0175a2e51f2d9319d1a26d211e0e397b6bef05c3b23bd"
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

      Then pick your mic and choose "Clearly Microphone" in your meeting app.
      No other setup is needed:
        clearly use "<mic name>"

      Uninstall the driver before `brew uninstall clearly`:
        sudo rm -rf /Library/Audio/Plug-Ins/HAL/ClearlyMic.driver && sudo killall coreaudiod
    EOS
  end

  test do
    assert_match "usage", shell_output("#{bin}/clearly help 2>&1")
  end
end
