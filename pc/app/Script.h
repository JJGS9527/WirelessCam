// UI test scripts: `WirelessCam.exe --script file.txt --out dir` runs one command per line
// (simulated mouse/keyboard input, screenshots) and then exits. Commands, coordinates in DIP:
//   size W H | move X Y | click X Y | dblclick X Y | down X Y | up X Y | drag X1 Y1 X2 Y2
//   wheel X Y NOTCHES [ctrl] | hwheel X Y NOTCHES | key [ctrl+][shift+][alt+]NAME | type TEXT
//   ime TEXT (IME result) | imecomp CURSOR TEXT (IME composition) | wait MS | shot NAME
//   popout-shot NAME | openscript PATH | openscript-fails PATH | log TEXT | quit
//   video PATH | relink PATH | wait-wave INDEX | wait-playhead SECONDS | wait-thumbnails N | wait-export
// Lines starting with # are comments. The log goes to <out>/script.log.
#pragma once

#include "app/MainWindow.h"

#include <cstdio>
#include <string>
#include <vector>

namespace app {

class ScriptRunner {
 public:
  ScriptRunner(MainWindow& main, std::wstring scriptPath, std::wstring outDir);
  ~ScriptRunner();
  void start();

 private:
  void step();
  bool run(const std::wstring& line, double* waitSeconds);
  void write(const std::wstring& line);

  MainWindow& main_;
  std::wstring scriptDir_;
  std::wstring outDir_;
  std::vector<std::wstring> lines_;
  size_t next_ = 0;
  int failures_ = 0;
  double deadline_ = 0;
  FILE* log_ = nullptr;
};

}  // namespace app
