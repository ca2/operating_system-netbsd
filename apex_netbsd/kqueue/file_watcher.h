/**
	Implementation header file for OSX based on KEvent.

	@author James Wynn
	@date 4/15/2009

	Copyright (c) 2009 James Wynn (james@jameswynn.com)

	Permission is hereby granted, free of charge, to any person obtaining a copy
	of this software and associated documentation files (the "Software"), to deal
	in the Software without restriction, including without limitation the rights
	to uxse, cxopy, mxodify, mxerge, pxublish, dxistribute, sxublicense, and/or sxell
	copies of the Software, and to permit persons to whom the Software is
	furnished to do so, subject to the following conditions:

	The above copyright notice and this permission notice shall be included in
	all copies or substantial portions of the Software.

	THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
	IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
	FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
	AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
	LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
	OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
	THE SOFTWARE.
*/
#pragma once

#include "acme/filesystem/watcher/watcher.h"
#include "acme/filesystem/watcher/watch.h"

#include <chrono>
#include <filesystem>
#include <map>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace apex_netbsd
{

   class kqueue_watch : virtual public ::file::watch
   {
   public:

      ~kqueue_watch() override;

      bool open(const ::file::path & pathFolder, bool bRecursive) override;
      bool file_watch_step() override;

   private:

      struct entry
      {
         struct stat status{};
         int descriptor = -1;
         bool modified = false;

         entry() = default;
         entry(const entry &) = delete;
         entry & operator=(const entry &) = delete;
         ~entry();
      };

      using entry_map = std::map<std::filesystem::path, entry>;
      using changes = std::vector<std::pair<std::filesystem::path, ::file::e_action>>;

      bool refresh(changes * notifications);
      bool register_entry(entry_map::value_type & item);

      std::filesystem::path m_root;
      entry_map m_entries;
      int m_queue = -1;
      bool m_rescan = false;
      std::chrono::steady_clock::time_point m_retry = std::chrono::steady_clock::time_point::max();
   };

   class kqueue_watcher : virtual public ::file::watcher
   {
   public:

      bool file_watcher_step() override;
   };

} // namespace apex_netbsd
