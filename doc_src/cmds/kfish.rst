.. _cmd-kfish:

kfish - 内核级shell命令
=======================

Synopsis
--------

::

    kfish status
    kfish load
    kfish kill PID [--brutal]
    kfish lookup PID VIRTUAL_ADDRESS
    kfish walk PID DEPTH VIRTUAL_ADDRESS
    kfish take
    kfish asm PID HEXCODE

Description
-----------

``kfish`` 是内核级shell支持命令，与 ``kfish.ko`` 内核模块配合使用，提供四级页表操作能力。

Subcommands
-----------

``status``
    显示kfish内核模块状态（已加载、回收页数、暴力kill次数）。

``load``
    加载kfish内核模块（需要root权限）。

``kill PID [--brutal]``
    发送SIGKILL到指定进程。使用 ``--brutal`` 时，会直接暴力回收目标进程的四级页表虚拟内存，释放所有物理页后再终结进程。

``lookup PID VIRTUAL_ADDRESS``
    解析指定进程虚拟地址对应的物理地址（虚拟地址为十六进制）。

``walk PID DEPTH VIRTUAL_ADDRESS``
    遍历指定层级的页表条目。DEPTH: 0=PUD, 1=PMD, 2=PTE。

``take``
    夺取pid 0控制权，提升权限为root并挂载到init进程下（需要root权限）。

``asm PID HEXCODE``
    向指定进程注入十六进制机器码。

Example
-------

::

    > kfish status
    status: loaded

    > kfish kill 12345 --brutal
    kfish: 进程 12345 已暴力回收 1962 页，四级页表已清空

Notes
-----

``kill --brutal`` 是危险操作，会绕过内核常规的进程退出路径直接回收页表，可能导致目标进程未保存数据丢失。
