/**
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

	James Wynn james@jameswynn.com
*/
#include "framework.h"
#include "file_watcher.h"
#include "acme/filesystem/watcher/action.h"
#include "acme/parallelization/synchronous_lock.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/event.h>
#include <unistd.h>

namespace apex_netbsd
{

   namespace fs = std::filesystem;

   namespace
   {
      bool same_file(const struct stat & left, const struct stat & right)
      {
         return left.st_dev == right.st_dev && left.st_ino == right.st_ino
            && (left.st_mode & S_IFMT) == (right.st_mode & S_IFMT);
      }
   }

   kqueue_watch::entry::~entry()
   {
      if (descriptor != -1)
      {
         ::close(descriptor);
      }
   }

   kqueue_watch::~kqueue_watch()
   {
      if (m_queue != -1)
      {
         ::close(m_queue);
      }
   }

   bool kqueue_watch::open(const ::file::path & pathFolder, bool bRecursive)
   {
      ::file::watch::open(pathFolder, bRecursive);

      std::error_code error;
      m_root = fs::absolute(fs::path(pathFolder.c_str()), error);
      if (error)
      {
         return false;
      }

      m_queue = ::kqueue1(O_CLOEXEC);
      if (m_queue == -1 || !refresh(nullptr))
      {
         return false;
      }

      auto root = m_entries.find(m_root);
      return root != m_entries.end() && root->second.descriptor != -1;
   }

   bool kqueue_watch::register_entry(entry_map::value_type & item)
   {
      auto & [path, watched] = item;
      const bool directory = S_ISDIR(watched.status.st_mode);
      const int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK
         | (directory ? O_DIRECTORY : 0) | (path == m_root ? 0 : O_NOFOLLOW);

      int descriptor = ::open(path.c_str(), flags);
      if (descriptor == -1)
      {
         return false;
      }

      struct stat actual{};
      if (::fstat(descriptor, &actual) == 0 && same_file(watched.status, actual))
      {
         struct kevent event;
         EV_SET(&event, descriptor, EVFILT_VNODE, EV_ADD | EV_CLEAR,
            NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE | NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB,
            0, reinterpret_cast<decltype(event.udata)>(&item));
         if (::kevent(m_queue, &event, 1, nullptr, 0, nullptr) == 0)
         {
            watched.descriptor = descriptor;
            return true;
         }
      }

      ::close(descriptor);
      return false;
   }

   bool kqueue_watch::refresh(changes * notifications)
   {
      std::map<fs::path, struct stat> snapshot;
      struct stat rootStatus{};
      if (::stat(m_root.c_str(), &rootStatus) == 0)
      {
         if (S_ISDIR(rootStatus.st_mode))
         {
            snapshot.emplace(m_root, rootStatus);
         }
      }
      else if (errno != ENOENT && errno != ENOTDIR)
      {
         return false;
      }

      if (!snapshot.empty())
      {
         std::error_code error;
         auto scan = [&](auto iterator)
         {
            for (; !error && iterator != decltype(iterator)(); iterator.increment(error))
            {
               const auto & path = iterator->path();
               struct stat status{};
               if (::lstat(path.c_str(), &status) == 0)
               {
                  snapshot.emplace(path, status);
               }
               else if (errno != ENOENT && errno != ENOTDIR)
               {
                  return false;
               }
            }
            return !error;
         };

         // Keep the previous listing if enumeration fails partway through.
         constexpr auto options = fs::directory_options::skip_permission_denied;
         if (!(m_bRecursive
            ? scan(fs::recursive_directory_iterator(m_root, options, error))
            : scan(fs::directory_iterator(m_root, error))))
         {
            return false;
         }
      }

      for (auto iterator = m_entries.begin(); iterator != m_entries.end();)
      {
         const auto & [path, watched] = *iterator;
         auto current = snapshot.find(path);
         if (current != snapshot.end() && same_file(watched.status, current->second))
         {
            ++iterator;
            continue;
         }

         if (notifications && path != m_root)
         {
            notifications->emplace_back(path, ::file::e_action_delete);
         }
         // Closing the descriptor also removes its knote from the queue.
         iterator = m_entries.erase(iterator);
      }

      // Retry while the watched root is missing. Rescan once after adding a
      // directory descriptor to cover changes between enumeration and EV_ADD.
      m_rescan = false;
      bool retry = snapshot.empty();
      for (const auto & [path, status] : snapshot)
      {
         auto [iterator, inserted] = m_entries.try_emplace(path);
         auto & watched = iterator->second;
         // Unreadable regular files can still be compared by metadata.
         if (!inserted && watched.descriptor == -1 && S_ISREG(status.st_mode))
         {
            const auto & previous = watched.status;
            watched.modified = previous.st_size != status.st_size
               || previous.st_mtim.tv_sec != status.st_mtim.tv_sec
               || previous.st_mtim.tv_nsec != status.st_mtim.tv_nsec
               || previous.st_ctim.tv_sec != status.st_ctim.tv_sec
               || previous.st_ctim.tv_nsec != status.st_ctim.tv_nsec;
         }
         watched.status = status;
         if (inserted && notifications && path != m_root)
         {
            notifications->emplace_back(path, ::file::e_action_add);
         }

         const bool directory = S_ISDIR(status.st_mode);
         if (watched.descriptor == -1
            && (S_ISREG(status.st_mode) || (directory && (m_bRecursive || path == m_root))))
         {
            const bool registered = register_entry(*iterator);
            m_rescan |= directory && registered;
            retry |= !registered;
         }
      }

      using clock = std::chrono::steady_clock;
      m_retry = retry ? clock::now() + std::chrono::seconds(1) : clock::time_point::max();
      return true;
   }

   bool kqueue_watch::file_watch_step()
   {
      struct kevent events[64];
      const struct timespec timeout{};
      const int count = ::kevent(m_queue, nullptr, 0, events, 64, &timeout);
      if (count < 0)
      {
         return errno == EINTR;
      }

      for (int index = 0; index < count; ++index)
      {
         const auto & event = events[index];
         auto & [path, watched] = *reinterpret_cast<entry_map::value_type *>(event.udata);

         if (event.fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE))
         {
            m_rescan = true;
         }
         if (event.fflags & NOTE_REVOKE)
         {
            ::close(watched.descriptor);
            watched.descriptor = -1;
         }

         if (S_ISDIR(watched.status.st_mode))
         {
            m_rescan |= (event.fflags & NOTE_WRITE) != 0;
            watched.modified |= (event.fflags & NOTE_ATTRIB) != 0;
         }
         else
         {
            watched.modified |= (event.fflags & (NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB)) != 0;
         }
      }

      changes notifications;
      using clock = std::chrono::steady_clock;
      const bool rescan = m_rescan || clock::now() >= m_retry;
      if (rescan && !refresh(&notifications))
      {
         m_rescan = false;
         m_retry = clock::now() + std::chrono::seconds(1);
      }
      if (count > 0 || rescan)
      {
         for (auto & [path, watched] : m_entries)
         {
            if (watched.modified && path != m_root)
            {
               notifications.emplace_back(path, ::file::e_action_modify);
            }
            watched.modified = false;
         }
      }

      for (const auto & [path, action] : notifications)
      {
         ::file::action notification;
         notification.m_pfilewatch = this;
         notification.m_pathFolder = m_pathFolder;
         notification.m_pathFile = path.lexically_relative(m_root).c_str();
         notification.m_eaction = action;
         handle_action(&notification);
      }

      return true;
   }

   bool kqueue_watcher::file_watcher_step()
   {
      ::file::file_watch_array watches;
      {
         synchronous_lock lock(synchronization(), DEFAULT_SYNCHRONOUS_LOCK_SUFFIX);
         for (auto & item : m_watchset)
         {
            watches.add(item.item());
         }
      }

      // Poll without holding the registry lock across listener callbacks.
      for (auto & watch : watches)
      {
         watch->file_watch_step();
      }
      task_sleep(100_ms);
      return true;
   }

} // namespace apex_netbsd
