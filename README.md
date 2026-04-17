# OS Orange Problem - 2

**Name:** Upadrasta Naga Sarvani  
**SRN:** PES2UG24CS567  
**Sem-4, Section-J**

**Repository:** https://github.com/sarvaniun/PES2UG24CS567-pes-vcs

## Screenshots

### Phase 1: Object Storage

#### 1A – `./test_objects` Output
![Phase 1A](screenshots/1a.png)

#### 1B – Sharded Object Store Structure
![Phase 1B](screenshots/1b.png)

### Phase 2: Tree Objects

#### 2A – `./test_tree` Output
![Phase 2A](screenshots/2a.png)

#### 2B – Raw Tree Object Hexdump
![Phase 2B](screenshots/2b.png)

### Phase 3: Index (Staging Area)

#### 3A – `pes init` → `pes add` → `pes status`
![Phase 3A](screenshots/3a.png)

#### 3B – Contents of `.pes/index`
![Phase 3B](screenshots/3b.png)

### Phase 4: Commits and History

#### 4A – `pes log` Output
![Phase 4A](screenshots/4a.png)

#### 4B – Object Store Growth (`find .pes -type f | sort`)
![Phase 4B](screenshots/4b.png)

#### 4C – Branch Reference and HEAD
![Phase 4C](screenshots/4c.png)

### Final Integration Test

#### `make test-integration` Output
![Integration Test](screenshots/integration.png)

## Analysis Questions

**Q5.1:** To implement `pes checkout <branch>`, the `.pes/HEAD` file must be updated to contain the symbolic reference `ref: refs/heads/<branch>`. The commit hash stored in `.pes/refs/heads/<branch>` is then read, and the corresponding tree object is retrieved from the object store. The working directory is recursively populated with the files and directories listed in that tree, overwriting any existing tracked files. The operation is complex because the working directory may contain uncommitted modifications or untracked files that conflict with the target tree. The checkout procedure must detect such conflicts and abort without overwriting user data, which requires comparing the working tree state against both the index and the target tree before applying changes.

**Q5.2:** Detecting a dirty working directory conflict when switching branches can be performed using only the index and the object store. For each file tracked in the index, the recorded metadata (modification time and size) is compared with the actual file metadata obtained via `stat()`. If a discrepancy exists, the file's contents are hashed and compared against the blob hash stored in the index. A mismatch indicates uncommitted changes. The target branch's tree object is then examined to determine the expected blob hash for the same path. If the working file's hash differs from the staged hash and the target tree requires a different blob, the checkout must be aborted to prevent data loss. This approach relies solely on index metadata and blob hashes without requiring a full working directory scan.

**Q5.3:** A detached HEAD state occurs when `.pes/HEAD` contains a raw commit hash instead of a symbolic branch reference. Commits made in this state create new commit objects with the current HEAD as parent, and HEAD is updated to point directly to the new commit hash. Because no branch reference is modified, these commits become unreachable once HEAD is moved to a different reference (e.g., by checking out a branch). The commit objects remain in the object store and can be recovered if the commit hash is known or discovered by scanning the object store for unreferenced commit objects. Recovery involves manually creating a new branch reference that points to the desired commit hash.

**Q6.1:** Garbage collection of unreachable objects can be implemented using a mark-and-sweep traversal. Starting from all known roots—such as branch heads in `.pes/refs/heads/`—each reachable commit is visited, and its tree hash is recursively traversed to mark all referenced tree and blob objects. A hash table is an appropriate data structure for tracking marked object IDs, providing constant-time membership queries. After marking all reachable objects, any file in `.pes/objects/` whose hash is not in the marked set is deleted. For a repository with 100,000 commits and 50 branches, assuming an average of ten new objects per commit, the traversal would visit approximately one million objects.

**Q6.2:** Concurrent execution of garbage collection and commit operations introduces a race condition that can lead to repository corruption. A commit operation writes new blob and tree objects to disk, then creates a commit object, and finally updates the branch reference. If garbage collection runs after the blobs and trees are written but before the branch reference is updated, the newly created objects appear unreachable and may be deleted. The subsequent reference update then points to missing objects. Git mitigates this issue through several mechanisms: objects are written under temporary names and renamed atomically; garbage collection typically ignores objects younger than a configurable grace period; and lock files prevent concurrent modification of critical references.
## Commit History

This repository contains at least 5 commits per phase, showing incremental progress. All required TODO functions have been implemented, and the code follows the provided structure.

**Submission Date:** 17/04/2026
**Platform:** Ubuntu 25.10

---